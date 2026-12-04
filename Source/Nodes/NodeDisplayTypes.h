#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

/*  The display readouts NodeStateSnapshot.h carries for a few node kinds,
    split out of their processor headers.

    DESIGN NOTE: NodeStateSnapshot.h used to include seven processor
    headers just to size these arrays and name these structs. Every
    <Kind>Traits.cpp includes the snapshot, so touching any of those
    processor headers recompiled about 70 translation units. Each
    processor re-exports its own entries here under its old nested name
    (GranularProcessor::DisplayState, FilterProcessor::spectrumBandCount,
    ...), so call sites are unchanged. Keep this header free of JUCE and
    of every other Loom header. */

namespace loom
{

// FilterProcessor::spectrumBandCount
inline constexpr int kFilterSpectrumBandCount = 24;

// ParametricEqProcessor::spectrumBandCount
inline constexpr int kParametricEqSpectrumBandCount = 64;

// VocoderProcessor::maxBands
inline constexpr int kVocoderMaxBands = 32;

// SaturationProcessor::transferPointCount / TransferCurve
inline constexpr int kSaturationTransferPointCount = 128;
using SaturationTransferCurve = std::array<float, (size_t) kSaturationTransferPointCount>;

// ArpeggiatorProcessor::maxDisplayNotes / displayChord / DisplayState
inline constexpr int kArpeggiatorMaxDisplayNotes = 16;
inline constexpr int kArpeggiatorDisplayChord = -2;   // heldIndex value: every held note sounds

struct ArpeggiatorDisplayState
{
    int count = 0;                                   // held notes, capped at kArpeggiatorMaxDisplayNotes
    std::array<int, (size_t) kArpeggiatorMaxDisplayNotes> pitches {};
    int heldIndex = -1;                              // -1 idle, kArpeggiatorDisplayChord in Chord mode
    int octave = 0;
};

// GranularProcessor::maxDisplayGrains / livePeakBuckets / GrainDisplay / DisplayState
inline constexpr int kGranularMaxDisplayGrains = 32;
inline constexpr int kGranularLivePeakBuckets = 128;

struct GranularGrainDisplay
{
    float position = 0.0f;   // 0..1, Position's own axis
    float level = 0.0f;      // window * envelope, 0..1
};

struct GranularDisplayState
{
    int count = 0;
    bool live = false;       // the grains read the live ring
    std::array<GranularGrainDisplay, (size_t) kGranularMaxDisplayGrains> grains {};
};

// PitchTrackerProcessor::displayFrames / DisplayState
inline constexpr int kPitchTrackerDisplayFrames = 64;   // ring of recent hops

struct PitchTrackerDisplayState
{
    float note = -1.0f;            // the newest voiced hop's fractional note, -1 unvoiced
    float confidence = 0.0f;
    float levelDb = -100.0f;
    int sounding = -1;             // MIDI note this node holds on, -1 none
    float framesPerSecond = 0.0f;  // hop rate, so the UI can scale its trail in time
    uint64_t framesTotal = 0;      // hops written since construction
    int frameCount = 0;            // new hops since the last read, oldest first
    std::array<float, (size_t) kPitchTrackerDisplayFrames> framePitch {};
    std::array<int, (size_t) kPitchTrackerDisplayFrames> frameNote {};
};

// EnvelopeFollowerProcessor::displayFrames / DisplayState
inline constexpr int kEnvelopeFollowerDisplayFrames = 128;   // ring of recent display hops

struct EnvelopeFollowerDisplayState
{
    float framesPerSecond = 0.0f;  // hop rate, so the UI can scale its history in time
    uint64_t framesTotal = 0;      // hops written since construction
    int frameCount = 0;            // new hops since the last read, oldest first
    // Per hop: the detector's input level as linear amplitude (pre-Gain),
    // and Mod Out in [0, 1]. Both are the hop's maximum.
    std::array<float, (size_t) kEnvelopeFollowerDisplayFrames> frameInput {};
    std::array<float, (size_t) kEnvelopeFollowerDisplayFrames> frameOutput {};
};

// MidiNoteActivityRing::capacity / its read() result (MidiNoteActivity.h),
// MIDI Transpose and MIDI Velocity's live note markers.
inline constexpr int kMidiNoteActivityEvents = 32;   // ring of recent Note Ons

struct MidiNoteActivityEvent
{
    uint8_t inNote = 0;
    uint8_t inVelocity = 0;
    uint8_t outNote = 0;
    uint8_t outVelocity = 0;
};

struct MidiNoteActivityState
{
    uint64_t eventsTotal = 0;   // Note Ons recorded since construction
    int eventCount = 0;         // new since the last read, oldest first
    std::array<MidiNoteActivityEvent, (size_t) kMidiNoteActivityEvents> events {};
};

} // namespace loom
