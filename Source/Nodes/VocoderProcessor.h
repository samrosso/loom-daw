#pragma once

#include "NodeDisplayTypes.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <atomic>

namespace loom
{

/** Channel vocoder backing NodeKind::Vocoder. Stereo Carrier In (bus 0),
    stereo Modulator (bus 1), stereo Out.

    The modulator (summed to mono) runs through a bank of Bands bandpass
    filters log-spaced from Low Freq to High Freq. Each band's level drives
    an envelope follower (Attack/Release). The carrier runs through a
    matching bank, each band scaled by its modulator envelope and summed.
    Formant moves the carrier bank by up to an octave against the
    modulator's, so the voice reads higher or lower without retuning the
    carrier. Width scales every band's bandwidth around the natural one
    the band spacing gives.

    Carrier picks the carrier signal: External reads Carrier In; Saw and
    Noise are built in, so a voice alone on Modulator is enough. Saw plays
    at Pitch (a MIDI note number, continuous so it can be modulated).
    Mix blends that same carrier (dry) with the vocoded signal.

    Sibilance adds the modulator's own content above sibilanceCutoffHz on
    top of the vocoded signal, so consonants (s, t, f) survive a carrier
    with little high end. Freeze holds every band envelope where it is.

    DESIGN NOTE, filters: each band is two cascaded TPT state-variable
    bandpasses (4th order) on both the modulator and the carrier side.
    A single 2nd-order band leaks too much into its neighbours at 16+
    bands, which smears the formants and costs intelligibility. The TPT
    form stays stable while Formant or Width are modulated, so the
    coefficients are simply recomputed at block rate whenever an input
    to them changes. Zero latency.

    DESIGN NOTE, level: a vocoder's output is a product of two signals,
    so its level scales with both and falls as bands narrow. The wet sum
    is multiplied by wetMakeup * sqrt(Bands / 16). With either built-in
    carrier, a broadband modulator comes out within a few dB of its own
    level (VocoderProcessorTests checks this). The Noise carrier runs
    hotter than the Saw (0.8 vs 0.5 peak) because a saw packs its energy
    into the low bands. Output Gain trims from there.

    Live display: getBandLevels() copies each band's modulator envelope,
    normalised to [0, 1] over displayFloorDb..0 dBFS, written at the end
    of every block (plain relaxed atomics). */
class VocoderProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr uint32_t carrierParamId = 1;
    static constexpr uint32_t pitchParamId = 2;
    static constexpr uint32_t bandsParamId = 3;
    static constexpr uint32_t lowFreqParamId = 4;
    static constexpr uint32_t highFreqParamId = 5;
    static constexpr uint32_t widthParamId = 6;
    static constexpr uint32_t formantParamId = 7;
    static constexpr uint32_t attackParamId = 8;
    static constexpr uint32_t releaseParamId = 9;
    static constexpr uint32_t sibilanceParamId = 10;
    static constexpr uint32_t freezeParamId = 11;
    static constexpr uint32_t mixParamId = 12;
    static constexpr uint32_t outputGainParamId = 13;

    // Declaration order is the Carrier select's option order (the UI's
    // STEPPED_OPTION_LABELS["vocoder"]["Carrier"]).
    enum class Carrier { External = 0, Saw = 1, Noise = 2 };

    // The Bands select's options, by index.
    static constexpr std::array<int, 6> bandCountOptions { 8, 12, 16, 20, 24, 32 };
    static constexpr int maxBands = kVocoderMaxBands;   // NodeDisplayTypes.h
    static constexpr int defaultBandsIndex = 2;   // 16

    static constexpr float sibilanceCutoffHz = 4000.0f;
    static constexpr float wetMakeup = 18.0f;
    static constexpr float displayFloorDb = -60.0f;

    [[nodiscard]] static int bandCountForIndex (int index) noexcept
    {
        return bandCountOptions[(size_t) juce::jlimit (0, (int) bandCountOptions.size() - 1, index)];
    }

    VocoderProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;

    // The band count in use and each band's display level, lowest band
    // first. `out` must hold maxBands values; entries past the count are 0.
    int getBandLevels (float* out) const noexcept;

    // Centre frequency of band `index` of `count` on the modulator side.
    [[nodiscard]] static float bandCentreHz (int index, int count, float lowHz, float highHz) noexcept;

    const juce::String getName() const override { return "Vocoder"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    // Cytomic TPT state-variable filter: shared coefficients, per-filter state.
    struct SvfCoeffs
    {
        float k = 1.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
        void set (double sampleRate, float hz, float q) noexcept;
    };

    struct SvfState
    {
        float ic1 = 0.0f, ic2 = 0.0f;
        void reset() noexcept { ic1 = ic2 = 0.0f; }

        // Unity-peak bandpass.
        float bandpass (const SvfCoeffs& c, float x) noexcept
        {
            const auto v3 = x - ic2;
            const auto v1 = c.a1 * ic1 + c.a2 * v3;
            const auto v2 = ic2 + c.a2 * ic1 + c.a3 * v3;
            ic1 = 2.0f * v1 - ic1;
            ic2 = 2.0f * v2 - ic2;
            return c.k * v1;
        }

        float highpass (const SvfCoeffs& c, float x) noexcept
        {
            const auto v3 = x - ic2;
            const auto v1 = c.a1 * ic1 + c.a2 * v3;
            const auto v2 = ic2 + c.a2 * ic1 + c.a3 * v3;
            ic1 = 2.0f * v1 - ic1;
            ic2 = 2.0f * v2 - ic2;
            return x - c.k * v1 - v2;
        }
    };

    struct BandFilter
    {
        SvfState stage[2];
        void reset() noexcept { stage[0].reset(); stage[1].reset(); }
        float process (const SvfCoeffs& c, float x) noexcept { return stage[1].bandpass (c, stage[0].bandpass (c, x)); }
    };

    void updateCoefficients() noexcept;
    void resetFilters() noexcept;
    float nextInternalCarrierSample (Carrier which, float phaseIncrement) noexcept;

    std::atomic<int> carrier { 0 };
    std::atomic<float> pitchNote { 45.0f };
    std::atomic<int> bandsIndex { defaultBandsIndex };
    std::atomic<float> lowFreqHz { 100.0f };
    std::atomic<float> highFreqHz { 8000.0f };
    std::atomic<float> width { 1.0f };
    std::atomic<float> formantSemitones { 0.0f };
    std::atomic<float> attackMs { 5.0f };
    std::atomic<float> releaseMs { 60.0f };
    std::atomic<float> sibilance { 0.0f };
    std::atomic<bool> freeze { false };
    std::atomic<float> mix { 1.0f };
    std::atomic<float> outputGainDb { 0.0f };

    std::array<std::atomic<float>, (size_t) maxBands> bandLevels {};
    std::atomic<int> displayBandCount { 0 };

    double currentSampleRate = 44100.0;

    // Audio-thread state.
    int activeBands = 0;
    float coeffLow = -1.0f, coeffHigh = -1.0f, coeffWidth = -1.0f, coeffFormant = -1000.0f;
    std::array<SvfCoeffs, (size_t) maxBands> modCoeffs {};
    std::array<SvfCoeffs, (size_t) maxBands> carCoeffs {};
    std::array<BandFilter, (size_t) maxBands> modFilters {};
    std::array<std::array<BandFilter, (size_t) maxBands>, 2> carFilters {};
    std::array<float, (size_t) maxBands> envelopes {};
    SvfCoeffs sibilanceCoeffs;
    SvfState sibilanceFilter[2];

    double sawPhase = 0.0;
    juce::Random noise;

    juce::SmoothedValue<float> mixSmoothed, sibilanceSmoothed, outputGainSmoothed;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VocoderProcessor)
};

} // namespace loom
