#include "ParamOptionLabels.h"
#include "DrumSynthLayout.h"
#include "HardwareInputProcessor.h"

#include <map>

namespace loom
{

namespace
{
using Labels = juce::StringArray;

const Labels noteNames { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
const Labels divisions { "1/32", "1/16", "1/8", "1/4", "1/2", "1/1", "2/1", "4/1", "8/1", "16/1" };
const Labels noteMods { "Straight", "Dotted", "Triplet" };
const Labels switchModes { "Manual", "Sequence", "Random", "Trigger" };
const Labels waveforms { "Sine", "Triangle", "Square", "Saw", "Noise", "Custom" };
const Labels saturationModes { "Soft", "Hard", "Tube", "Fuzz", "Fold", "Sine Fold", "Rectify", "Crush", "Custom" };
const Labels scales { "Major", "Dorian", "Phrygian", "Lydian", "Mixolydian", "Natural Minor", "Locrian",
                      "Harmonic Minor", "Major Pentatonic", "Minor Pentatonic", "Chromatic", "Custom",
                      "Melodic Minor", "Harmonic Major", "Blues", "Whole Tone", "Diminished",
                      "Hirajoshi", "In", "Yo", "Iwato", "Kumoi" };

Labels numbered (int first, int last, const juce::String& lowest = {})
{
    Labels out;
    for (int i = first; i <= last; ++i)
        out.add (i == first && lowest.isNotEmpty() ? lowest : juce::String (i));
    return out;
}

// MIDI 60 is C3, as in the frontend.
Labels pitchNames (int low, int high)
{
    Labels out;
    for (int p = low; p <= high; ++p)
        out.add (noteNames[p % 12] + juce::String (p / 12 - 2));
    return out;
}

Labels signedNumbers (int low, int high)
{
    Labels out;
    for (int i = low; i <= high; ++i)
        out.add (i > 0 ? "+" + juce::String (i) : juce::String (i));
    return out;
}

// Off, then every scale but Custom, as SequencerProcessor maps it.
Labels sequencerScales()
{
    Labels out { "Off" };
    for (int i = 0; i < scales.size(); ++i)
        if (scales[i] != "Custom")
            out.add (scales[i]);
    return out;
}

// Stereo pairs first, then mono channels.
Labels hardwareInputChannels()
{
    Labels out;
    for (int k = 0; k < HardwareInputProcessor::stereoChoices; ++k)
        out.add (juce::String (k * 2 + 1) + "/" + juce::String (k * 2 + 2) + " stereo");
    for (int c = 0; c < HardwareInputProcessor::monoChoices; ++c)
        out.add (juce::String (c + 1) + " mono");
    return out;
}

Labels drumSynthTypes()
{
    Labels out;
    for (const auto& spec : drumsynth::typeSpecs)
        out.add (spec.name);
    return out;
}

Labels ccNames()
{
    const std::map<int, const char*> named { { 1, "Mod Wheel" }, { 2, "Breath" }, { 4, "Foot" }, { 7, "Volume" },
                                             { 10, "Pan" }, { 11, "Expression" }, { 64, "Sustain" },
                                             { 71, "Resonance" }, { 74, "Cutoff" } };
    Labels out;
    for (int i = 0; i < 128; ++i)
    {
        const auto it = named.find (i);
        out.add (it != named.end() ? juce::String (i) + " " + it->second : juce::String (i));
    }
    return out;
}

// Order matches ChordShapes.h shapes.
const Labels chordShapes { "Major", "Minor", "Power", "Sus2", "Sus4", "Dim", "Aug", "6", "m6", "7", "Maj7", "m7",
                           "m7b5", "Dim7", "Add9", "9", "Maj9", "m9", "m11", "13", "7#9" };

// Scale Fit's scales without Custom, see ChordShapes.h.
Labels chordScales()
{
    Labels out;
    for (int i = 0; i < scales.size(); ++i)
        if (scales[i] != "Custom")
            out.add (scales[i]);
    return out;
}

std::map<juce::String, Labels> chordLabels()
{
    std::map<juce::String, Labels> out {
        { "Mode", { "Shape", "Scale", "Learn" } },
        { "Chord", chordShapes },
        { "Root", noteNames },
        { "Scale", chordScales() },
        { "Size", { "Triad", "7th", "9th", "11th", "13th" } },
        { "Stack", { "3rds", "Sus2", "Sus4", "4ths" } },
        { "Voicing", { "Close", "Drop 2", "Drop 3", "Drop 2+4", "Open" } },
        { "Bass", { "Off", "-1 oct", "-2 oct" } },
        { "Omit", { "None", "Root", "5th" } },
        { "Input", { "Poly", "Mono", "Legato" } },
        { "Direction", { "Up", "Down", "Alternate", "Random" } },
        { "Length", { "1 slot", "2 slots", "3 slots", "4 slots", "5 slots", "6 slots", "7 slots", "8 slots" } },
        { "Advance", { "Step", "Note", "Clock", "Keys" } },
        { "Anchor", { "Key", "Input" } },
        { "On Change", { "Hold", "Follow", "Retrig" } },
        { "Quantize", { "Off", "1/16", "1/8", "1/4", "Bar" } },
        { "Inversion", signedNumbers (-3, 3) },
        { "Step", numbered (1, 8) },
        { "Shift", signedNumbers (-7, 7) },
        { "Register", { "Input", "Fixed" } },
        { "Clock From", { "Song", "Play" } },
    };

    Labels halfBeats;
    for (int h = 1; h <= 32; ++h)
        halfBeats.add (h % 2 == 0 ? juce::String (h / 2) : juce::String (h * 0.5, 1));

    Labels slotChords { "Auto" };
    slotChords.addArray (chordShapes);
    slotChords.add ("Learned");
    slotChords.add ("Rest");
    for (int n = 1; n <= 8; ++n)
    {
        const auto slot = "Slot " + juce::String (n) + " ";
        out[slot + "Degree"] = { "I", "II", "III", "IV", "V", "VI", "VII", "8", "9", "10", "11", "12" };
        out[slot + "Alter"] = { "Double Flat", "Flat", "Natural", "Sharp", "Double Sharp" };
        out[slot + "Chord"] = slotChords;
        out[slot + "Inversion"] = signedNumbers (-3, 3);
        out[slot + "Beats"] = halfBeats;
    }
    return out;
}

using Table = std::map<juce::String, std::map<juce::String, Labels>>;

Table buildTable()
{
    return {
        { "arpeggiator", { { "Mode", { "Up", "Down", "Up/Down", "Down/Up", "Random", "As Played", "Chord" } },
                           { "Rate", { "1/1", "1/2", "1/4", "1/8", "1/16", "1/32" } },
                           { "Feel", noteMods },
                           { "Octaves", numbered (1, 4) } } },
        { "audioLoop", { { "Loop Mode", { "Loop", "One-Shot" } },
                         { "Trigger Mode", { "Global", "Trigger", "Hold" } } } },
        { "audioSwitch", { { "Mode", switchModes } } },
        { "modSwitch", { { "Mode", switchModes } } },
        { "midiSwitch", { { "Mode", switchModes } } },
        { "chord", chordLabels() },
        { "compressor", { { "Detect", { "Peak", "RMS" } } } },
        { "delay", { { "L Division", divisions }, { "R Division", divisions },
                     { "L Mod", noteMods }, { "R Mod", noteMods } } },
        { "drumPattern", { { "Rate", divisions } } },
        { "drumSynth", { { "Type", drumSynthTypes() }, { "Listen", { "Any", "Root" } } } },
        { "envelope", { { "Attack Division", divisions }, { "Decay Division", divisions },
                        { "Release Division", divisions }, { "Attack Mod", noteMods },
                        { "Decay Mod", noteMods }, { "Release Mod", noteMods } } },
        { "filter", { { "Mode", { "Low-pass", "High-pass", "Band-pass", "Low-shelf", "High-shelf", "Peak" } },
                      { "Slope", { "6 dB/oct", "12 dB/oct", "24 dB/oct" } } } },
        { "gate", { { "Mode", { "Gate", "Expander" } } } },
        { "granular", { { "Source", { "Sample", "Live" } },
                        { "Window", { "Hann", "Triangle", "Tukey", "Perc" } } } },
        { "hardwareInput", { { "Channel", hardwareInputChannels() } } },
        { "lfo", { { "Waveform", { "Sine", "Triangle", "Square", "Saw" } } } },
        { "limiter", { { "Lookahead", [] { auto l = numbered (0, 10, "Off");
                                          for (int i = 1; i < l.size(); ++i) l.set (i, l[i] + " ms");
                                          return l; }() } } },
        { "looper", { { "Mode", { "Free", "Sync" } } } },
        { "math", { { "Op", { "Add", "Subtract", "Multiply", "Min", "Max", "Average", "Difference", "Abs",
                              "Invert", "Quantize", "Sample & Hold", "Compare" } } } },
        { "midiOutput", { { "Channel", numbered (0, 16, "Off") } } },
        { "midiSplitter", { { "Mode", { "Key", "Velocity", "Channel", "Round Robin" } } } },
        { "midiToControl", { { "CC Number", ccNames() } } },
        { "noiseModulator", { { "Steps", numbered (1, 24, "Off") }, { "Length", numbered (1, 32, "Off") },
                              { "Curve", { "Ease", "Lin", "Exp" } },
                              { "Retrig", { "Next", "Reset", "Hold" } } } },
        { "oscillator", { { "Waveform", waveforms }, { "B Waveform", waveforms },
                          { "Voice Mode", { "Poly", "Mono", "Legato" } },
                          { "Glide Mode", { "Always", "Legato" } },
                          { "Detune Curve", { "Linear", "Super" } },
                          { "Sub Shape", { "Sine", "Square" } },
                          { "Sub Octave", { "-1 oct", "-2 oct" } } } },
        { "parametricEq", { { "Type", { "Bell", "Low Shelf", "High Shelf", "Low Cut", "High Cut", "Notch" } },
                            { "Slope", { "12 dB/oct", "24 dB/oct", "48 dB/oct" } } } },
        { "phaser", { { "Stages", { "2", "4", "6", "8", "10", "12" } } } },
        { "pianoInput", { { "Timing", { "Direct", "Stable" } } } },
        { "pitchShifter", { { "Mode", { "Live", "HQ" } } } },
        { "pitchTracker", { { "Range Low", pitchNames (24, 96) }, { "Range High", pitchNames (24, 96) } } },
        { "recorder", { { "Bit Depth", { "16-bit", "24-bit", "32-bit float" } } } },
        { "reverb", { { "Mode", { "Room", "Chamber", "Hall", "Plate", "Ambient" } },
                      { "Interval", { "+12", "+7", "+19", "-12" } },
                      { "Division", divisions }, { "Note Mod", noteMods } } },
        { "sampler", { { "Voice Mode", { "Poly", "Mono", "Legato" } },
                       { "Glide Mode", { "Always", "Legato" } } } },
        { "saturation", { { "Mode A", saturationModes }, { "Mode B", saturationModes },
                          { "Stereo Mode", { "L/R", "M/S" } },
                          { "Oversampling", { "Off", "2x", "4x", "8x", "16x" } },
                          { "OS Filter", { "IIR", "FIR" } } } },
        { "scaleFit", { { "Root", noteNames }, { "Scale", scales },
                        { "Snap", { "Nearest", "Up", "Down", "Filter" } },
                        { "Degrees", signedNumbers (-14, 14) } } },
        { "sequencer", { { "Key", noteNames }, { "Rate", divisions },
                         { "Direction", { "Forward", "Reverse", "Ping-Pong", "Random" } },
                         { "Scale", sequencerScales() } } },
        { "vocoder", { { "Carrier", { "External", "Saw", "Noise" } },
                       { "Bands", { "8", "12", "16", "20", "24", "32" } } } },
    };
}
} // namespace

juce::StringArray paramOptionLabels (const juce::String& wireKind, const juce::String& paramName)
{
    static const Table table = buildTable();

    const auto kind = table.find (wireKind);
    if (kind == table.end())
        return {};

    // Parametric EQ names are "Band N Type".
    auto name = paramName;
    if (wireKind == "parametricEq" && name.startsWith ("Band "))
        name = name.fromLastOccurrenceOf (" ", false, false);

    const auto labels = kind->second.find (name);
    return labels != kind->second.end() ? labels->second : juce::StringArray();
}

} // namespace loom
