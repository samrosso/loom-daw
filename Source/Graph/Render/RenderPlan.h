#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace loom::render
{

/**
    Immutable, fully preallocated description of one graph topology, built
    on the message thread by RenderPlanBuilder and rendered on the audio
    thread (and, from Phase 2, on AudioWorkerPool's workers) by
    ParallelGraphRenderer. See the removed spec 2026-11-09-parallel-audio-graph-design (git history).

    "Immutable" means the topology: the arrays below never change after the
    build. Rendering does write into the per-node audio/MIDI buffers, the
    delay lines, the dependency counters and the cost averages, all of
    which were sized at build, so a pass never allocates.

    DESIGN NOTE, bit-identical with JUCE: every per-node step mirrors
    juce::AudioProcessorGraph's own RenderSequenceBuilder/NodeOp exactly,
    including the order several connections onto one pin are summed in
    (JUCE sums onto whichever source buffer it can reuse first, then the
    rest in std::set order) and whether a pin starts from a copy or from a
    cleared buffer. Float addition is not associative, so anything less
    exact would make fan-in of three or more sources differ in the last
    bit. The order is computed once at build and stored per pin, so it is
    also independent of which thread finishes first.
*/

enum class IoKind : std::uint8_t { none, audioIn, audioOut, midiIn, midiOut };

// Phased rendering (the Modulation block): which part of a device callback
// segment a node renders in. Only meaningful when RenderPlan::phased.
//   pre:  no sub-block node upstream. Rendered once, over the whole segment.
//   fine: a sub-block node, or one wedged between two. Rendered once per
//         Modulation block, so a route reaches it on time.
//   post: downstream of a fine node, upstream of none. Rendered once, over
//         the whole segment, after every fine pass.
// See ParallelGraphRenderer's DESIGN NOTE, phased rendering.
enum class RenderPhase : std::uint8_t { pre, fine, post };
constexpr int numRenderPhases = 3;

// One source feeding a destination pin.
struct PlanSource
{
    int node = 0;         // plan node index
    int channel = 0;      // source output channel
    int delayLine = -1;   // index into RenderPlan::delayLines, or -1
};

// One destination input channel. `cleared` mirrors JUCE starting the pin
// from a zeroed buffer and adding every source, rather than starting from
// a copy of the first source.
struct PlanPin
{
    int sourceBegin = 0;
    int sourceCount = 0;
    bool cleared = true;

    // Phase 3: the pin's one source feeds nothing else, so this node's
    // channel simply is the source's memory (JUCE's own in-place buffer
    // reuse) and the copy is skipped. Safe in parallel too: with no other
    // reader, nothing can observe the node overwriting it.
    bool aliased = false;
};

// One MIDI source, in merge order. `allEvents` mirrors JUCE's copy of the
// first (reused) source, which keeps every event; later sources are added
// over [0, numSamples) only.
struct PlanMidiSource
{
    int node = 0;
    bool allEvents = false;
    int delayLine = -1;   // index into RenderPlan::midiDelayLines, or -1
};

struct PlanNode
{
    juce::AudioProcessorGraph::Node::Ptr node;   // keeps the processor alive while this plan exists
    juce::AudioProcessor* processor = nullptr;
    std::uint32_t uid = 0;
    IoKind io = IoKind::none;

    int numIns = 0, numOuts = 0;
    int viewChannels = 0;    // channels processBlock sees: 0 when ins == outs == 0, else max (1, ins, outs)

    int pinBegin = 0;        // numIns pins in RenderPlan::pins
    int midiBegin = 0, midiCount = 0;
    int scratchChannel = -1; // RenderPlan::scratch channel for delayed fan-in, or -1
    int task = -1;

    // Written by the render step, read after the pass barrier: an output
    // node's bypass state at render time, as JUCE's AudioOutOp checks it.
    bool ioBypassed = false;

    juce::AudioBuffer<float> audio;   // max (1, ins, outs) x blockSize: this node's own storage
    std::vector<float*> channels;     // what the node reads and writes: own storage, or an aliased source's
    juce::MidiBuffer midi;

    // Events a vanished MIDI delay line still held for this node, carried
    // in at adoption (ParallelGraphRenderer::carryMidiDelayLines) and merged
    // into its next block at sample 0. Preallocated.
    juce::MidiBuffer carriedMidi;
    bool hasCarriedMidi = false;

    RenderPhase phase = RenderPhase::pre;

    // Phased plans only. A fine node feeding MIDI to a post node collects
    // every fine pass's output here, at its segment position, for the post
    // node to read once. A fine node reading a pre node's MIDI through a
    // delay line slices it into midiSlice first. Preallocated.
    bool accumulateMidi = false;
    juce::MidiBuffer midiAccum, midiSlice;
};

// MIDI latency compensation: delays one MIDI source by `delay` samples on
// its way into a destination, so it lines up with that destination's
// slowest input, the same rule DelayLine applies to audio.
//
// DESIGN NOTE, MIDI PDC: juce::AudioProcessorGraph compensates audio only.
// A MIDI cable from a path with less latency than the destination's
// slowest input (a latent plugin, the sandbox's one frame) used to arrive
// early by the difference: two MIDI paths merging into one synth drifted
// apart, and a synth fed MIDI direct plus audio through a latent plugin was
// misaligned with it. Events wait in `pending`, stamped relative to the
// current block's start; each block takes those due inside it and shifts
// the rest back by the block length, so it works for any pass length. The
// storage is preallocated and bounded: past the soft limit only Note Offs
// still get in, past the hard limit nothing does.
//
// Not covered: MIDI that crosses a node through shared state rather than
// a MidiBuffer (MIDI Clips inputs, ScaleFit Key/Chord, MIDI Splitter
// outputs). Their ordering connections carry no events.
struct MidiDelayLine
{
    // (destUid << 32 | midiChannelIndex), (srcUid << 32 | midiChannelIndex).
    std::uint64_t destKey = 0, sourceKey = 0;
    int delay = 0;
    juce::MidiBuffer pending, scratch;
    int usedBytes = 0;

    static constexpr int eventOverhead = 6;   // MidiBuffer's own per-event header
    static constexpr int softCapacity = 24 * 1024;
    static constexpr int hardCapacity = 32 * 1024;

    void prepare (int delaySamples)
    {
        delay = delaySamples;
        pending.ensureSize ((size_t) hardCapacity + 256);
        scratch.ensureSize ((size_t) hardCapacity + 256);
        pending.clear();
        scratch.clear();
        usedBytes = 0;
    }

    // Adds one event `delay` samples later than `samplePosition` (relative
    // to the current block). False if there was no room.
    bool push (const juce::uint8* data, int numBytes, int samplePosition) noexcept
    {
        const int need = numBytes + eventOverhead;
        const bool noteOff = numBytes == 3 && ((data[0] & 0xF0) == 0x80 || ((data[0] & 0xF0) == 0x90 && data[2] == 0));
        if (numBytes <= 0 || usedBytes + need > (noteOff ? hardCapacity : softCapacity))
            return false;

        pending.addEvent (data, numBytes, juce::jmax (0, samplePosition + delay));
        usedBytes += need;
        return true;
    }

    // Feeds this block's `source` events in, and appends to `out` those
    // now due in [0, numSamples).
    void process (const juce::MidiBuffer& source, int numSamples, juce::MidiBuffer& out) noexcept
    {
        for (const auto meta : source)
            push (meta.data, meta.numBytes, meta.samplePosition);

        out.addEvents (pending, 0, numSamples, 0);

        scratch.clear();
        scratch.addEvents (pending, numSamples, -1, -numSamples);
        pending.swapWith (scratch);

        usedBytes = 0;
        for (const auto meta : pending)
            usedBytes += meta.numBytes + eventOverhead;
    }

    [[nodiscard]] bool sameKey (const MidiDelayLine& other) const noexcept
    {
        return destKey == other.destKey && sourceKey == other.sourceKey;
    }

    [[nodiscard]] bool keyLess (const MidiDelayLine& other) const noexcept
    {
        return destKey != other.destKey ? destKey < other.destKey : sourceKey < other.sourceKey;
    }
};

// One latency compensation delay, exactly JUCE's DelayChannelOp.
struct DelayLine
{
    // Identifies the same compensation path across plans, so a rebuild that
    // leaves a path's delay unchanged can carry its contents over instead of
    // resetting it. (destUid << 32 | destChannel), (srcUid << 32 | srcChannel).
    std::uint64_t destKey = 0, sourceKey = 0;
    int delay = 0;
    std::vector<float> ring;
    int readIndex = 0, writeIndex = 0;

    void reset() noexcept
    {
        std::fill (ring.begin(), ring.end(), 0.0f);
        readIndex = 0;
        writeIndex = delay;
    }

    void process (float* data, int numSamples) noexcept
    {
        const int size = (int) ring.size();
        for (int i = numSamples; --i >= 0;)
        {
            ring[(size_t) writeIndex] = *data;
            *data++ = ring[(size_t) readIndex];

            if (++readIndex >= size) readIndex = 0;
            if (++writeIndex >= size) writeIndex = 0;
        }
    }

    [[nodiscard]] bool sameKey (const DelayLine& other) const noexcept
    {
        return destKey == other.destKey && sourceKey == other.sourceKey;
    }

    [[nodiscard]] bool keyLess (const DelayLine& other) const noexcept
    {
        return destKey != other.destKey ? destKey < other.destKey : sourceKey < other.sourceKey;
    }
};

// A unit of scheduling: one node, or (Phase 3) a fused linear chain.
struct PlanTask
{
    int nodeBegin = 0, nodeCount = 0;   // RenderPlan::taskNodes, in render order
    int succBegin = 0, succCount = 0;   // RenderPlan::successors
    int initialPending = 0;
    bool audioThreadOnly = false;
    RenderPhase phase = RenderPhase::pre;   // a fused chain never spans two phases
    float priority = 0.0f;              // longest measured downstream path, microseconds
    std::uint32_t key = 0;              // first node's uid, for cost carry-over
};

struct RenderPlan
{
    RenderPlan() noexcept { instances().fetch_add (1, std::memory_order_relaxed); }
    ~RenderPlan() { instances().fetch_sub (1, std::memory_order_relaxed); }
    RenderPlan (const RenderPlan&) = delete;
    RenderPlan& operator= (const RenderPlan&) = delete;

    // Plans alive right now, process-wide. The churn test checks none leak.
    static int liveCount() noexcept { return instances().load (std::memory_order_relaxed); }

    double sampleRate = 0.0;
    int blockSize = 0;
    int latencySamples = 0;

    std::vector<PlanNode> nodes;            // JUCE's serial order
    std::vector<PlanPin> pins;
    std::vector<PlanSource> sources;
    std::vector<PlanMidiSource> midiSources;
    std::vector<DelayLine> delayLines;      // sorted by key
    std::vector<MidiDelayLine> midiDelayLines;   // sorted by key
    std::vector<std::pair<std::uint32_t, int>> nodeIndexByUid;   // sorted by uid
    juce::AudioBuffer<float> scratch;       // one channel per node with delayed fan-in

    std::vector<PlanTask> tasks;            // a valid serial (topological) order
    std::vector<int> taskNodes;
    std::vector<int> successors;
    std::vector<int> initialReady;          // tasks with no predecessor, by priority
    std::unique_ptr<std::atomic<int>[]> pending;
    std::unique_ptr<std::atomic<float>[]> cost;   // per task, microseconds, moving average
    std::unique_ptr<std::atomic<float>[]> nodeCost;   // per node, same average, diagnostics only

    // Audio thread scratch for the parallelism estimate (one float per task).
    std::vector<float> pathScratch;

    std::vector<int> audioOutNodes;         // JUCE order: the pass sums them in this order
    std::vector<int> midiOutNodes;
    int numAudioThreadOnlyTasks = 0;

    // True when some nodes are fine and some non-IO nodes are not: only
    // then does a segment render in phases. Tasks per phase, for the
    // parallel/serial choice of each phase's run.
    bool phased = false;
    int phaseTaskCount[numRenderPhases] {};

private:
    static std::atomic<int>& instances() noexcept
    {
        static std::atomic<int> count { 0 };
        return count;
    }
};

} // namespace loom::render
