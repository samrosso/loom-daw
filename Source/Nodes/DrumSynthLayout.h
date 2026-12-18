#pragma once

#include <array>
#include <cstdint>
#include <optional>

namespace loom::drumsynth
{

// Index order is saved: append only.
enum class DrumType { Kick, Snare, Clap, Rim, Hat, Cymbal, Tom, Cowbell };
inline constexpr int numTypes = 8;
inline constexpr int maxKnobs = 8;

inline constexpr uint32_t midiInPortId = 1;
inline constexpr uint32_t audioOutPortId = 2;
inline constexpr uint32_t chokeInPortId = 3;

inline constexpr uint32_t typeParamId = 1;
inline constexpr uint32_t levelParamId = 2;
inline constexpr uint32_t panParamId = 3;
inline constexpr uint32_t velocityParamId = 4;
inline constexpr uint32_t rootParamId = 5;
inline constexpr uint32_t listenParamId = 6;
inline constexpr uint32_t keyTrackParamId = 7;
inline constexpr uint32_t tuneParamId = 8;
inline constexpr uint32_t voicesParamId = 9;
inline constexpr uint32_t bendRangeParamId = 10;
inline constexpr uint32_t chokeNoteParamId = 11;

// Choke Note at this value chokes on any note.
inline constexpr int chokeAnyNote = -1;
inline constexpr int maxVoices = 8;
inline constexpr float minLevelDb = -60.0f;
inline constexpr float maxLevelDb = 6.0f;

// Type t owns ids soundParamBase + t * idsPerType + local.
inline constexpr uint32_t soundParamBase = 100;
inline constexpr uint32_t idsPerType = 16;

[[nodiscard]] constexpr uint32_t soundParamId (int type, int local) noexcept
{
    return soundParamBase + (uint32_t) type * idsPerType + (uint32_t) local;
}

struct KnobSpec
{
    const char* name = "";
    float min = 0.0f;
    float max = 1.0f;
    float defaultValue = 0.0f;
    // Live knobs follow modulation; others latch per hit.
    bool live = false;
    bool logarithmic = false;
};

struct TypeSpec
{
    const char* name;
    const char* algorithm;
    int root;
    int voices;
    float keyTrack;
    // Default knobs at Root: worst noise seed peaks under -1 dBFS.
    float outputGain;
    int numKnobs;
    std::array<KnobSpec, maxKnobs> knobs;
};

// Knob order is each Type's local id order: append only.
// Hand-synced with ui/src/nodes/drumSynthShared.ts.
inline constexpr std::array<TypeSpec, numTypes> typeSpecs { {
    { "Kick", "Sine with pitch drop", 36, 1, 1.0f, 0.84f, 8, { {
        { "Pitch", 30.0f, 200.0f, 50.0f, true, true },
        { "Sweep", 0.0f, 48.0f, 36.0f },
        { "Sweep Time", 1.0f, 200.0f, 40.0f, false, true },
        { "Decay", 20.0f, 4000.0f, 420.0f, false, true },
        { "Hold", 0.0f, 500.0f, 0.0f },
        { "Click", 0.0f, 1.0f, 0.5f },
        { "Tone", 200.0f, 20000.0f, 8000.0f, true, true },
        { "Drive", 0.0f, 1.0f, 0.3f, true },
    } } },
    { "Snare", "Two drum modes plus snappy noise", 38, 2, 0.5f, 0.81f, 8, { {
        { "Pitch", 100.0f, 400.0f, 185.0f, true, true },
        { "Tone Decay", 20.0f, 800.0f, 130.0f, false, true },
        { "Modes", 0.0f, 1.0f, 0.4f, true },
        { "Bend", 0.0f, 12.0f, 4.0f },
        { "Snappy", 0.0f, 1.0f, 0.7f, true },
        { "Noise Decay", 20.0f, 1000.0f, 190.0f, false, true },
        { "Noise Tone", 1000.0f, 16000.0f, 6000.0f, true, true },
        { "Drive", 0.0f, 1.0f, 0.15f, true },
    } } },
    { "Clap", "Noise bursts through a band-pass", 39, 2, 0.0f, 1.02f, 6, { {
        { "Tone", 500.0f, 5000.0f, 1200.0f, true, true },
        { "Resonance", 0.0f, 1.0f, 0.45f, true },
        { "Bursts", 1.0f, 6.0f, 4.0f },
        { "Spacing", 2.0f, 30.0f, 9.0f },
        { "Tail", 20.0f, 2000.0f, 230.0f, false, true },
        { "Drive", 0.0f, 1.0f, 0.1f, true },
    } } },
    { "Rim", "Two short resonant modes", 37, 2, 0.5f, 0.86f, 6, { {
        { "Pitch", 200.0f, 2000.0f, 460.0f, true, true },
        { "Ratio", 1.5f, 4.0f, 3.7f, true },
        { "Decay", 5.0f, 200.0f, 30.0f, false, true },
        { "Click", 0.0f, 1.0f, 0.7f },
        { "Tone", 200.0f, 8000.0f, 1200.0f, true, true },
        { "Drive", 0.0f, 1.0f, 0.2f, true },
    } } },
    { "Hat", "Six squares, band-pass, high-pass", 42, 1, 0.0f, 2.7f, 6, { {
        { "Pitch", 200.0f, 800.0f, 400.0f, true, true },
        { "Decay", 5.0f, 2000.0f, 45.0f, false, true },
        { "Tone", 3000.0f, 16000.0f, 8000.0f, true, true },
        { "Color", 2000.0f, 12000.0f, 7000.0f, true, true },
        { "Noise", 0.0f, 1.0f, 0.3f, true },
        { "Spread", 0.0f, 1.0f, 0.0f, true },
    } } },
    { "Cymbal", "Six squares, two bands, two decays", 49, 4, 0.0f, 2.33f, 7, { {
        { "Pitch", 200.0f, 800.0f, 300.0f, true, true },
        { "Body Decay", 100.0f, 6000.0f, 1400.0f, false, true },
        { "Shimmer", 50.0f, 4000.0f, 600.0f, false, true },
        { "Balance", 0.0f, 1.0f, 0.5f, true },
        { "Tone", 3000.0f, 16000.0f, 5000.0f, true, true },
        { "Noise", 0.0f, 1.0f, 0.4f, true },
        { "Spread", 0.0f, 1.0f, 0.2f, true },
    } } },
    { "Tom", "Sine and fifth with skin noise", 45, 2, 1.0f, 0.82f, 7, { {
        { "Pitch", 50.0f, 500.0f, 110.0f, true, true },
        { "Bend", 0.0f, 24.0f, 9.0f },
        { "Bend Time", 5.0f, 300.0f, 50.0f, false, true },
        { "Decay", 50.0f, 2000.0f, 340.0f, false, true },
        { "Skin", 0.0f, 1.0f, 0.15f, true },
        { "Skin Tone", 500.0f, 8000.0f, 2000.0f, true, true },
        { "Drive", 0.0f, 1.0f, 0.15f, true },
    } } },
    { "Cowbell", "Two squares through a band-pass", 56, 2, 1.0f, 0.87f, 6, { {
        { "Pitch", 300.0f, 1200.0f, 540.0f, true, true },
        { "Ratio", 1.2f, 2.0f, 1.48f, true },
        { "Decay", 20.0f, 1500.0f, 300.0f, false, true },
        { "Snap", 0.0f, 1.0f, 0.6f },
        { "Tone", 1000.0f, 6000.0f, 2600.0f, true, true },
        { "Resonance", 0.0f, 1.0f, 0.5f, true },
    } } },
} };

struct SoundParam
{
    int type;
    int local;
};

// nullopt for shared ids and unused slots.
[[nodiscard]] constexpr std::optional<SoundParam> decodeSoundParamId (uint32_t id) noexcept
{
    if (id < soundParamBase)
        return std::nullopt;
    const auto offset = id - soundParamBase;
    const auto type = (int) (offset / idsPerType);
    const auto local = (int) (offset % idsPerType);
    if (type >= numTypes || local >= typeSpecs[(size_t) type].numKnobs)
        return std::nullopt;
    return SoundParam { type, local };
}

[[nodiscard]] constexpr int clampType (int type) noexcept
{
    return type < 0 ? 0 : (type >= numTypes ? numTypes - 1 : type);
}

} // namespace loom::drumsynth
