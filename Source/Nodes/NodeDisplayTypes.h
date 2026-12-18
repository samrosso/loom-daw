#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

/*  Display readouts used by NodeStateSnapshot.h.

    DESIGN NOTE: split out to limit rebuilds.
    Processor header edits hit ~70 files.
    Keep this header free of JUCE and Loom headers. */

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
inline constexpr int kArpeggiatorDisplayChord = -2;   // every held note sounds

// ChordProcessor::DisplayState. Slots are -1 when unused.
inline constexpr int kChordMaxDisplayNotes = 8;

struct ChordDisplayState
{
    int input = -1;
    int root = -1;
    int slot = -1;
    bool rest = false;
    bool held = false;
    int keyRoot = -1;   // held Key In pitch class
    int learn = -2;     // ChordProcessor::learnOff, Main or a slot
    int clockSlot = -1;
    float clockFraction = 0.0f;
    int count = 0;
    std::array<int, (size_t) kChordMaxDisplayNotes> pitches {};
    std::array<int, (size_t) kChordMaxDisplayNotes> velocities {};
    std::array<int, (size_t) kChordMaxDisplayNotes> delayMs {};
};

struct ArpeggiatorDisplayState
{
    int count = 0;                                   // capped at kArpeggiatorMaxDisplayNotes
    std::array<int, (size_t) kArpeggiatorMaxDisplayNotes> pitches {};
    int heldIndex = -1;                              // -1 idle, or kArpeggiatorDisplayChord
    int octave = 0;
};

// GranularProcessor::maxDisplayGrains / livePeakBuckets / GrainDisplay / DisplayState
inline constexpr int kGranularMaxDisplayGrains = 32;
inline constexpr int kGranularLivePeakBuckets = 128;

struct GranularGrainDisplay
{
    float position = 0.0f;   // 0..1
    float level = 0.0f;      // window * envelope, 0..1
};

struct GranularDisplayState
{
    int count = 0;
    bool live = false;       // reading the live ring
    std::array<GranularGrainDisplay, (size_t) kGranularMaxDisplayGrains> grains {};
};

// PitchTrackerProcessor::displayFrames / DisplayState
inline constexpr int kPitchTrackerDisplayFrames = 64;   // ring of recent hops

struct PitchTrackerDisplayState
{
    float note = -1.0f;            // fractional, -1 unvoiced
    float confidence = 0.0f;
    float levelDb = -100.0f;
    int sounding = -1;             // held MIDI note, -1 none
    float framesPerSecond = 0.0f;  // hop rate
    uint64_t framesTotal = 0;
    int frameCount = 0;            // new hops, oldest first
    std::array<float, (size_t) kPitchTrackerDisplayFrames> framePitch {};
    std::array<int, (size_t) kPitchTrackerDisplayFrames> frameNote {};
};

// EnvelopeFollowerProcessor::displayFrames / DisplayState
inline constexpr int kEnvelopeFollowerDisplayFrames = 128;   // ring of recent hops

struct EnvelopeFollowerDisplayState
{
    float framesPerSecond = 0.0f;  // hop rate
    uint64_t framesTotal = 0;
    int frameCount = 0;            // new hops, oldest first
    // Hop maxima: pre-Gain input, and Mod Out.
    std::array<float, (size_t) kEnvelopeFollowerDisplayFrames> frameInput {};
    std::array<float, (size_t) kEnvelopeFollowerDisplayFrames> frameOutput {};
};

// MidiNoteActivityRing::capacity and `read()` results.
// For MIDI Transpose and MIDI Velocity's live note markers.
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
    uint64_t eventsTotal = 0;
    int eventCount = 0;         // new events, oldest first
    std::array<MidiNoteActivityEvent, (size_t) kMidiNoteActivityEvents> events {};
};

} // namespace loom
