#pragma once

#include "../Graph/GraphTypes.h"
#include "../Graph/TripleBuffer.h"
#include "ModulatableParam.h"
#include "ParameterizedNode.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_core/juce_core.h>
#include <juce_dsp/juce_dsp.h>

#include <array>
#include <atomic>
#include <vector>

namespace loom
{

/**
    A MIDI-triggered, polyphonic synth-tone source backing NodeKind::Oscillator
    - the "real playable instrument" counterpart to LfoProcessor's control-rate
    waveform generator, producing audio-rate output instead of a modulation
    value. One MIDI In, one mono FM In audio input for patchable audio-rate
    phase modulation (see the FM DESIGN NOTE below - still an instrument,
    like Sampler or a hosted synth plugin, not an effect), one stereo
    Audio Out.

    Structurally mirrors SamplerProcessor: up to numVoices notes at once, a
    note-on past that steals the oldest still-active voice, retriggering in
    place if the same pitch is already sounding, and the identical four-stage
    ADSR shape (Attack ramps 0->1, Decay ramps 1->Sustain's level, Sustain
    holds at that level, Release ramps down from wherever the envelope
    actually was when note-off arrived) - see SamplerProcessor.h's own doc
    comment for the exact envelope contract, unchanged here.

    Each voice is itself a small stack of up to maxUnisonVoices detuned
    sub-oscillators (UnisonDetune spreads them symmetrically around the
    voice's true pitch in cents, UnisonVoices=1 collapsing to a single plain
    oscillator with zero overhead beyond one unused loop iteration) - a
    classic "supersaw"-style unison stack. Each sub-oscillator starts at its
    own fixed phase offset (unisonStartPhase in the .cpp), so the stack is
    decorrelated from the first sample instead of spiking in phase at the
    onset, and the sum is scaled by 1/sqrt(N): the RMS of N decorrelated
    sub-oscillators, so loudness stays roughly constant across UnisonVoices.
    The offsets are fixed, not random, so Reset Phase's onset is still
    identical on every note.

    DESIGN NOTE, waveform shape: Sine/Noise are computed directly (a
    polynomial accurate to float precision, see fastSine() in the .cpp, and
    juce::Random). Triangle/Square/Saw use a naive closed-form formula
    plus a polynomial correction at each discontinuity: PolyBLEP for the
    steps of Square/Saw, PolyBLAMP (its integral) for the slope corners of
    Triangle. Unlike LfoProcessor, this runs at audio rate where naive-
    waveform aliasing is audible as harsh, pitch-dependent artifacts. Both
    corrections need only the phase and the per-sample phase step, no
    lookahead and no state, so every waveform except Noise is a pure
    function of phase. Triangle is sine-aligned (0 at phase 0, rising), so
    the Phase knob means the same thing for both.

    DESIGN NOTE, pitch: like SamplerProcessor, tracks the incoming MIDI note
    directly (no fixed-root resampling needed here - an oscillator has no
    source material to resample, so a played note maps straight to a
    frequency via the standard 440Hz-at-A4/12-TET formula) plus CoarseTune
    (semitones), FineTune (cents) and the MIDI pitch wheel (+-2 semitones,
    applied at the event's sample, unsmoothed like most hardware synths),
    applied identically to every unison sub-oscillator before its own
    per-voice unison spread is added on top.

    DESIGN NOTE, MIDI: note on/off, the sustain pedal (CC64, holds note-offs
    like GranularProcessor), All Notes Off (releases), All Sound Off (cuts
    every voice at once, a panic) and Reset All Controllers (pedal up, bend
    centred). Always On ignores note-offs and the pedal, and ignores note-ons
    while the transport is stopped, since the voice would be released again
    on the next block.

    DESIGN NOTE, latency: reported as 0. The FM path's decimation filter
    delays that path by ~30 samples, but the plain path has no delay, and
    FM is off for most oscillators. Reporting the FM figure made the plain
    path play early against every compensated path and grew the graph's
    latency for nothing. With FM engaged the output lands that much late
    instead, under a millisecond.

    DESIGN NOTE, FM: an optional mono "FM In" audio bus phase-modulates
    every currently-active voice identically (the same external sample
    pushes every voice's phase each tick, matching how a modular synth
    patches one CV/audio signal across multiple voices) - not per-voice
    independent modulation. It is true phase modulation, DX7 style: each
    sample renders at carrierPhase + FM Amount * FMIn, in cycles, so FM
    Amount 1 lets a full-scale input push the phase a whole cycle early or
    late. The carrier's own phase accumulator never sees FM In. An earlier
    version added FM In to the phase increment instead, which integrates it:
    frequency modulation with a deviation of FM Amount times the sample rate
    in Hz, so the knob was noise above ~0.05, the timbre changed with the
    sample rate, and a DC input detuned the carrier.
    Self/cross FM feedback loops are not supported:
    GraphModel's existing Tarjan cycle check already rejects wiring this
    node's own Audio Out (or another node that loops back) into its own FM
    In, the same as any other illegal cycle in Loom today - see
    GraphModel's cycle-legality carve-out (currently FeedbackDelay-only).
    See processBlock's own DESIGN NOTE for the oversampled render path this
    unlocks.

    DESIGN NOTE, overhaul (params 17-34, ports 4-5): every addition defaults
    to today's sound, and the block render path stays bit-identical to the
    per-sample loop for every feature it covers.
      - Voice: Poly, Mono or Legato. Mono and Legato keep a held-note stack
        and play one voice, last note priority; Mono retriggers the
        envelope from its current level, Legato never does. Glide is a
        constant-time linear slide in semitones; Glide Mode Legato only
        slides while another note is held. Voices caps polyphony at 1-16.
        Velocity scales how much note velocity matters. Bend Range sets the
        wheel's reach.
      - Unison: Spread pans the subs across the stereo field with the
        node's own linear balance law, so the centre sub is untouched.
        Blend trades the centre sub(s) against the outer ones, loudness
        normalised over the weights. Detune Curve Super bunches the inner
        subs closer than the outer ones. Drift is a slow per-sub random
        pitch wander, up to +-8 cents, updated once per block.
      - Layers: Osc B is a second waveform per unison sub with its own
        tuning, blended by A/B Mix. Ring crossfades to A x B, per channel,
        on the normalised unison sums. Sub is one sine or square per voice,
        one or two octaves under A. B's Custom shares A's drawn table. FM
        In phase-modulates Osc A only; B and Sub always take the plain path.
      - Env Out and Gate Out are unipolar Control outs: the newest voice's
        envelope, and 1 while any voice is held.
    Deliberate cuts: hard sync (a clean one needs a stateful sync-BLEP that
    also cancels B's own wrap correction) and internal B-to-A FM (wire a
    second Oscillator into FM In instead).

    DESIGN NOTE, pitch rate: pitch is per sample whenever it moves inside a
    block, so a knob drag, a Low quality route, a glide or a router ramp all
    sweep smoothly. Steady pitch keeps the per-block cache and the block
    render path. Under an FM pre-pass a voice still holds its block-start
    pitch, including mid-glide, since the pre-pass renders the whole block
    ahead from it.
*/
struct SourceValueBlock;

class OscillatorProcessor final : public juce::AudioProcessor, public ParameterizedNode
{
public:
    static constexpr int numVoices = 16;
    static constexpr int defaultPolyphony = 8;
    static constexpr int maxUnisonVoices = 7;

    static constexpr uint32_t gainParamId = 1;
    // Gain is dB, -60 dB is silence - see DecibelRange.
    static constexpr DecibelRange gainRange { -60.0f, 6.0f, true };
    static constexpr uint32_t waveformParamId = 2;
    static constexpr uint32_t coarseTuneParamId = 3;
    static constexpr uint32_t fineTuneParamId = 4;
    static constexpr uint32_t pulseWidthParamId = 5;
    static constexpr uint32_t unisonVoicesParamId = 6;
    static constexpr uint32_t unisonDetuneParamId = 7;
    static constexpr uint32_t attackParamId = 8;
    static constexpr uint32_t decayParamId = 9;
    static constexpr uint32_t sustainParamId = 10;
    static constexpr uint32_t releaseParamId = 11;
    static constexpr uint32_t panParamId = 12;
    static constexpr uint32_t fmAmountParamId = 13;
    static constexpr uint32_t phaseParamId = 14;
    static constexpr uint32_t resetPhaseParamId = 15;
    static constexpr uint32_t alwaysOnParamId = 16;

    // Overhaul params, appended. See the overhaul DESIGN NOTE above.
    static constexpr uint32_t voiceModeParamId = 17;
    static constexpr uint32_t glideParamId = 18;
    static constexpr uint32_t glideModeParamId = 19;
    static constexpr uint32_t polyphonyParamId = 20;
    static constexpr uint32_t velocityAmountParamId = 21;
    static constexpr uint32_t bendRangeParamId = 22;
    static constexpr uint32_t unisonSpreadParamId = 23;
    static constexpr uint32_t unisonBlendParamId = 24;
    static constexpr uint32_t detuneCurveParamId = 25;
    static constexpr uint32_t driftParamId = 26;
    static constexpr uint32_t bWaveformParamId = 27;
    static constexpr uint32_t bCoarseParamId = 28;
    static constexpr uint32_t bFineParamId = 29;
    static constexpr uint32_t abMixParamId = 30;
    static constexpr uint32_t ringParamId = 31;
    static constexpr uint32_t subLevelParamId = 32;
    static constexpr uint32_t subShapeParamId = 33;
    static constexpr uint32_t subOctaveParamId = 34;

    // Sub Level is dB like Gain, its bottom stop silence (the default).
    static constexpr DecibelRange subLevelRange { -60.0f, 0.0f, true };
    static constexpr float maxGlideMs = 2000.0f;
    static constexpr float maxBendRange = 24.0f;
    static constexpr double maxDriftCents = 8.0;

    // Control outs, after MIDI In (1), Audio Out (2) and FM In (3).
    static constexpr uint32_t envOutPortId = 4;
    static constexpr uint32_t gateOutPortId = 5;

    enum class Waveform { Sine = 0, Triangle = 1, Square = 2, Saw = 3, Noise = 4, Custom = 5 };
    enum class VoiceMode { Poly = 0, Mono = 1, Legato = 2 };
    enum class GlideMode { Always = 0, Legato = 1 };
    enum class DetuneCurve { Linear = 0, Super = 1 };
    enum class SubShape { Sine = 0, Square = 1 };

    // Length of the single-cycle wavetable Waveform::Custom renders from -
    // the user's drawn curve is sampled into this on setWaveformCurve(), and
    // the audio-thread render does a wrapped linear interpolation into it
    // (renderWaveform's Custom case in the .cpp). A power of two so that
    // per-sample read can mask instead of modulo. 2048 is plenty for a
    // hand-drawn shape and keeps the 3-slot snapshot at 24KB total; there is
    // no band-limiting/mip set, so a very steep drawn shape at a high note
    // is band-limited through a mip set, see kMipLevels.
    static constexpr int kWavetableSize = 2048;

    // DESIGN NOTE, Custom band-limiting: the drawn table is stored as one
    // mip per octave. Level L keeps harmonics up to 1024 >> L, cut in the
    // FFT domain on the message thread (setWaveformCurve). The render picks
    // the first level whose top harmonic sits at or under Nyquist for the
    // sub-oscillator's real phase step, so nothing folds back. Level 0 is
    // the drawn table itself. Levels switch without a crossfade; a glide
    // across an octave boundary can step the brightness slightly.
    static constexpr int kMipLevels = 11;

    // The shape a "Custom" oscillator shows before the user draws anything -
    // a bipolar, DC-free triangle. Shared verbatim by this processor's
    // constructor (so a bare processor in a test isn't silent) and
    // ProjectController::buildDescriptor (so descriptor.oscillatorWaveform
    // and the freshly-constructed processor agree from the start), the same
    // single-source-of-truth contract every scalar param default here keeps.
    [[nodiscard]] static std::vector<CurveLfoPoint> defaultWaveformCurve();

    OscillatorProcessor();

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;
    using juce::AudioProcessor::processBlock;

    void setParamValue (uint32_t paramId, float value) override;
    void setParamValueRamp (uint32_t paramId, const float* values, int numSamples) override;
    void setParamModulated (uint32_t paramId, int mode) override;

    // Message-thread only, called from GraphModel in response to a bridge
    // setOscillatorWaveform call (and once by GraphModel::addLiveNode right
    // after construction). Samples `points` - the user's drawn curve, sorted
    // ascending by x, x/y/curve already clamped by
    // ProjectController::setOscillatorWaveform - into one cycle of the
    // Waveform::Custom wavetable, then publishes it through the same
    // TripleBuffer CurveLfoProcessor::setCurve uses. An empty `points` list leaves the current
    // table unchanged.
    void setWaveformCurve (const std::vector<CurveLfoPoint>& points);

    // Message-thread-safe poll of the newest-triggered still-active voice's
    // envelope level, or -1 when nothing is currently sounding - same
    // "plain audio-thread-written, message-thread-read atomic" readout
    // contract SamplerProcessor::getCurrentPlaybackFraction established for
    // its own UI visualizer.
    [[nodiscard]] float getCurrentEnvelopeLevel() const noexcept
    {
        return currentEnvelopeLevel.load (std::memory_order_relaxed);
    }

    // Message thread, before the processor goes live (restoreLiveState).
    // Router-owned cells for Env Out and Gate Out; nullptr leaves one unfed.
    void setOutputCells (SourceValueBlock* env, SourceValueBlock* gate) noexcept
    {
        envCell = env;
        gateCell = gate;
    }

    // Test-only, read between processBlock calls: the sounding pitch, in
    // MIDI notes, of the newest active voice, or -1 when nothing sounds.
    [[nodiscard]] double newestVoicePitchForTests() const noexcept
    {
        const Voice* newest = nullptr;
        for (const auto& v : voices)
            if (v.active && (newest == nullptr || v.voiceOrder > newest->voiceOrder))
                newest = &v;
        return newest != nullptr ? newest->pitch : -1.0;
    }

    // Test-only: how many voices are active.
    [[nodiscard]] int activeVoiceCountForTests() const noexcept
    {
        int n = 0;
        for (const auto& v : voices)
            n += v.active ? 1 : 0;
        return n;
    }

    // Test-only, set before processing starts. See forceGeneralRenderPath.
    void setForceGeneralRenderPathForTests (bool shouldForce) noexcept { forceGeneralRenderPath = shouldForce; }

    // Test-only, read between processBlock calls on the same thread: does
    // any active voice (held, pedal-held or releasing) play `note`?
    [[nodiscard]] bool isNoteActiveForTests (int note) const noexcept
    {
        for (const auto& v : voices)
            if (v.active && v.note == note)
                return true;
        return false;
    }

    const juce::String getName() const override { return "Oscillator"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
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
    enum class EnvelopePhase { Attack, Decay, Sustain, Release };

    struct Voice
    {
        bool active = false;
        int note = 60;
        // velocityGain glides to velocityTarget over 5 ms full scale. A
        // retrigger or steal of a sounding voice keeps its envelope level,
        // so a velocity step there would be an audible click.
        float velocityGain = 1.0f;
        float velocityTarget = 1.0f;
        EnvelopePhase phase = EnvelopePhase::Attack;
        float envelopeLevel = 0.0f;
        uint64_t voiceOrder = 0;   // for oldest-voice-steal

        // Its note-off arrived while the sustain pedal was down, so it keeps
        // sounding until the pedal comes up.
        bool heldByPedal = false;

        // The sounding pitch in MIDI notes. Equal to `note` except mid-glide,
        // where it slides by glideStep per sample for glideSamplesLeft more
        // samples, then lands exactly on `note`.
        double pitch = 60.0;
        double glideStep = 0.0;
        int glideSamplesLeft = 0;

        // Audio-thread only, one phase accumulator per unison sub-oscillator
        // - only the first `unisonVoices` entries are ever advanced/read in
        // a given block, see .cpp.
        std::array<double, (size_t) maxUnisonVoices> unisonPhase {};

        // Osc B, one per unison sub like A, and the Sub oscillator.
        std::array<double, (size_t) maxUnisonVoices> bPhase {};
        double subPhase = 0.0;

        // Drift: each sub's wander in [-1, 1] and where it is heading. A new
        // target is drawn when driftCountdown (samples) runs out.
        std::array<float, (size_t) maxUnisonVoices> drift {};
        std::array<float, (size_t) maxUnisonVoices> driftTarget {};
        int driftCountdown = 0;

        // True once this voice's decimator has been fed by the FM pre-pass
        // and still holds this voice's own history. Cleared, with the
        // decimator reset, whenever the voice's phase trajectory changes
        // (a fresh start or a new note, see handleNoteOn) and when FM
        // engages for a voice whose decimator sat idle. A voice that is
        // not warm spends one "warming" block feeding its decimator while
        // the plain render stays audible, since a cold filter outputs near
        // silence for its own length. See processBlock's FM DESIGN NOTE.
        bool fmOversamplerWarm = false;

        // Crossfade between the plain render and the decimated FM render,
        // counting down. The decimator delays its output by ~30 samples, so
        // switching paths outright is a jump even with a warm filter. Set
        // after a warming block (fade-in) and when FM disengages (fade-out).
        // A countdown rather than a flag, because a block can be shorter
        // than fmCrossfadeSamples. 0 means not crossfading.
        int fmCrossfadeSamplesRemaining = 0;

        // Direction of the crossfade above: into the FM render, or out of
        // it back to the plain one. Meaningless while it is 0.
        bool fmCrossfadeIsFadeIn = false;
    };

    std::array<Voice, numVoices> voices;
    uint64_t nextVoiceOrder = 0;   // audio-thread only

    // FM oversampling - the first block-based oversampling subsystem in
    // this codebase (see the removed spec 2026-08-24-oscillator-fm-design (git history)'s "Risks called out explicitly"). Fixed 4x
    // (factorExponent 2). `fmInUpsampler` upsamples the shared external
    // FM-In signal ONCE per block (its processSamplesUp is the only method
    // ever called on it - its processSamplesDown is never used). Each
    // voice's own `voiceOversamplers[v]` instead generates that voice's
    // *own* carrier waveform directly at the oversampled rate (summed
    // across its active unison sub-oscillators - decimating the sum is
    // equivalent to decimating each sub-oscillator separately, since
    // decimation is linear) and decimates it back down - each needs its
    // own persistent filter state because a voice runs continuously across
    // many blocks while a note is held, not just within one block.
    static constexpr int fmOversampleFactorExponent = 2;   // 2^2 = 4x

    // Length of the crossfade applied whenever a voice's FM rendering
    // switches on or off (see Voice::fmCrossfadeSamplesRemaining), longer
    // than the decimator's ~30-sample group delay. A crossfade reversed
    // mid-flight keeps its blend weight continuous instead, so its window
    // can be shorter. ~1.45ms at 44.1kHz.
    static constexpr int fmCrossfadeSamples = 64;

    std::unique_ptr<juce::dsp::Oversampling<float>> fmInUpsampler;

    // Two channels each: Unison Spread makes a voice's A render stereo.
    // Both channels are always decimated, the right one a copy of the left
    // while Spread is off, so neither filter is ever cold when Spread moves.
    std::array<std::unique_ptr<juce::dsp::Oversampling<float>>, numVoices> voiceOversamplers;

    // Scratch buffers - sized once in prepareToPlay to the largest block
    // size JUCE will ever call processBlock with; never resized/allocated
    // inside processBlock itself.
    juce::AudioBuffer<float> fmInBusScratch;        // maxBlockSize, mono
    juce::AudioBuffer<float> silentUpsampleFeed;    // maxBlockSize, stereo, always zero
    int maxBlockSizeSeen = 0;

    // Working rows, maxBlockSize long. See the Row enum in the .cpp.
    juce::AudioBuffer<float> blockScratch;

    // The FM pre-pass's phase offset per oversampled sample, in cycles:
    // FM In times FM Amount, shared by every voice. maxBlockSize * 4 long.
    juce::AudioBuffer<float> pmScratch;

    // The last phase offset of the previous block, so the first sample's
    // PolyBLEP step width sees the real change across the block boundary.
    float lastPmOffset = 0.0f;

    // Test-only: sends every block down the general per-sample loop, so the
    // parity test can compare the two render paths sample for sample.
    bool forceGeneralRenderPath = false;

    // Always On's state as of the previous block, to catch it switching off
    // - see processBlock.
    bool alwaysOnLastBlock = false;

    // Whether FM was engaged (FM Amount != 0) in the previous block, to
    // catch the blocks where it engages and disengages. See processBlock.
    bool fmEngagedLastBlock = false;

    ModulatableParam gain { 0.794f };   // -2 dB, the descriptor default
    ModulatableParam pan { 0.0f };
    ModulatableParam coarseTune { 0.0f };
    ModulatableParam fineTune { 0.0f };
    ModulatableParam pulseWidth { 0.5f };
    ModulatableParam unisonDetuneCents { 0.0f };
    ModulatableParam fmAmount { 0.0f };
    ModulatableParam unisonSpread { 0.0f };
    ModulatableParam unisonBlend { 0.5f };
    ModulatableParam bCoarseTune { 0.0f };
    ModulatableParam bFineTune { 0.0f };
    ModulatableParam abMix { 0.0f };
    ModulatableParam ringAmount { 0.0f };
    ModulatableParam subGain { 0.0f };   // linear, from Sub Level's dB

    std::atomic<int> voiceMode { 0 };
    std::atomic<int> glideMode { 0 };
    std::atomic<int> polyphony { defaultPolyphony };
    std::atomic<int> detuneCurve { 0 };
    std::atomic<int> bWaveform { 3 };   // Saw
    std::atomic<int> subShape { 0 };
    std::atomic<int> subOctave { 0 };   // 0 = one octave down, 1 = two
    std::atomic<float> glideMs { 0.0f };
    std::atomic<float> velocityAmount { 1.0f };
    std::atomic<float> bendRange { 2.0f };
    std::atomic<float> driftAmount { 0.0f };

    std::atomic<int> waveform { 0 };          // Waveform, stored as int for atomic<>
    std::atomic<int> unisonVoices { 1 };
    std::atomic<int> resetPhaseEnabled { 0 };   // stepped {0,1} boolean, like waveform/unisonVoices above

    // Always On: stepped {0,1} boolean, like resetPhaseEnabled above. Bypasses
    // the Attack/Decay/Sustain/Release knobs entirely - a voice ramps to full
    // level over a small fixed internal fade (see processBlock's own
    // kAlwaysOnFadeSeconds) instead of the user's ADSR, note-off no longer
    // releases it (handleNoteOff becomes a no-op while this is set), and the
    // oscillator free-triggers itself at note 60 the instant the transport
    // starts if nothing is already sounding - so it plays for as long as, and
    // only as long as, the transport is running, with or without any MIDI
    // input at all. A note-on is still fully honoured for pitch and (per
    // Reset Phase) phase retriggering; only the envelope's gating is bypassed.
    // Monophonic, last note wins: a note-on releases every other sounding
    // voice (handleNoteOn), since no note-off will ever do it.
    std::atomic<int> alwaysOnEnabled { 0 };

    // Waveform::Custom's single-cycle wavetable, published message-thread ->
    // audio-thread via the same TripleBuffer CurveLfoProcessor/
    // SequencerProcessor use. It replaced a round-robin of three slots and
    // one published index, which a fast burst of edits could lap mid-read.
    // The audio thread claims the latest table once per block and reads it
    // read-only for the whole block.
    struct WaveformSnapshot
    {
        // kMipLevels tables back to back, level 0 first. On the heap,
        // sized once at construction: three slots inline would make the
        // processor ~270 KB, too big for a stack-built test instance.
        std::vector<float> table = std::vector<float> ((size_t) (kWavetableSize * kMipLevels), 0.0f);
    };
    TripleBuffer<WaveformSnapshot> waveformTables;   // message thread writes, audio thread reads

    // Message-thread only: the FFT and its work area for the mip set.
    std::unique_ptr<juce::dsp::FFT> mipFft;
    std::vector<float> mipSpectrum, mipWork;

    std::atomic<float> attackMs { 5.0f };
    std::atomic<float> decayMs { 100.0f };
    std::atomic<float> sustainLevel { 1.0f };
    std::atomic<float> releaseMs { 80.0f };

    // Starting phase (0-1 turns) applied to every unison sub-oscillator
    // whenever handleNoteOn actually resets unisonPhase - a fresh voice
    // always, or any note-on when resetPhaseEnabled is set. Only ever read
    // at that discrete moment, never per-sample, so - like attackMs/
    // sustainLevel above - a plain atomic needs no SmoothedValue ramp.
    std::atomic<float> phaseOffset { 0.0f };

    // UI envelope readout - see getCurrentEnvelopeLevel()'s doc comment.
    std::atomic<float> currentEnvelopeLevel { -1.0f };

    double currentSampleRate = 44100.0;
    juce::Random noiseRandom;

    // MIDI controller state, audio-thread only. See the MIDI DESIGN NOTE.
    // The wheel is kept normalised to [-1, 1] so a Bend Range change
    // re-scales a held bend.
    bool sustainPedalDown = false;
    double pitchWheelNormalised = 0.0;
    double pitchBendSemitones = 0.0;

    // Mono and Legato's held keys, oldest first. Audio-thread only.
    static constexpr int maxHeldNotes = 16;
    std::array<int, (size_t) maxHeldNotes> heldNotes {};
    int numHeldNotes = 0;

    // The newest voice handleNoteOn started or moved, -1 before any. Glide
    // starts from its pitch, and Env Out follows it.
    int newestVoice = -1;
    int lastNoteOn = -1;

    juce::Random driftRandom { 0x5eed };

    SourceValueBlock* envCell = nullptr;
    SourceValueBlock* gateCell = nullptr;

    void handleNoteOn (int note, float velocity);
    void handleMonoNoteOn (int note, float velocity);
    void handleNoteOff (int note);
    void handleSustainPedal (bool down);
    void pushHeldNote (int note) noexcept;
    void removeHeldNote (int note) noexcept;
    void glideVoiceTo (Voice& v, int note, double fromPitch) noexcept;
    void seedDrift (Voice& v) noexcept;
    void updateDrift (int numSamples, int unisonCount) noexcept;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (OscillatorProcessor)
};

} // namespace loom
