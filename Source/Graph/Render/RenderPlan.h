#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace loom::render
{

/**
    Preallocated description of one graph topology.
    Built on the message thread, rendered on audio threads.

    Topology never changes. Buffers, delays and counters do.
    All are sized at build: passes never allocate.

    DESIGN NOTE: bit-identical with JUCE's NodeOp, deliberately.
    That includes pin summing order and copy or clear.
    Float addition is not associative: fan-in would differ.
    Order is fixed at build, whatever thread finishes first.
*/

enum class IoKind : std::uint8_t { none, audioIn, audioOut, midiIn, midiOut };

// Which part of a phased segment renders a node.
//   pre:  nothing sub-block upstream. Once per segment.
//   fine: sub-block or wedged between. Once per Modulation block.
//   post: downstream of fine only. Once, after fine passes.
// See ParallelGraphRenderer's DESIGN NOTE.
enum class RenderPhase : std::uint8_t { pre, fine, post };
constexpr int numRenderPhases = 3;

// One source feeding a destination pin.
struct PlanSource
{
    int node = 0;         // plan node index
    int channel = 0;      // source output channel
    int delayLine = -1;   // index into RenderPlan::delayLines, or -1
};

// `cleared` mirrors JUCE summing into a zeroed buffer.
struct PlanPin
{
    int sourceBegin = 0;
    int sourceCount = 0;
    bool cleared = true;

    // The sole reader reuses the source's memory in place.
    // Safe in parallel: nobody else observes it.
    bool aliased = false;
};

// `allEvents` mirrors JUCE's first source keeping every event.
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
    int viewChannels = 0;    // processBlock's channel count, 0 without any I/O

    int pinBegin = 0;        // numIns pins in RenderPlan::pins
    int midiBegin = 0, midiCount = 0;
    int scratchChannel = -1; // RenderPlan::scratch channel for delayed fan-in, or -1
    int task = -1;

    // Bypass state at render time, read after the barrier.
    bool ioBypassed = false;

    juce::AudioBuffer<float> audio;   // this node's own storage
    std::vector<float*> channels;     // what the node reads and writes: own storage, or an aliased source's
    juce::MidiBuffer midi;

    // Events from vanished delay lines, merged at sample 0.
    // Preallocated.
    juce::MidiBuffer carriedMidi;
    bool hasCarriedMidi = false;

    RenderPhase phase = RenderPhase::pre;

    // Phased only. midiAccum collects fine MIDI for post nodes.
    // midiSlice slices delayed pre MIDI. Preallocated.
    bool accumulateMidi = false;
    juce::MidiBuffer midiAccum, midiSlice;
};

// Delays a MIDI source to match the slowest input.
//
// DESIGN NOTE: JUCE compensates audio only.
// Faster MIDI paths would arrive early and misalign.
// Pending events are stamped relative to block start.
// So any pass length works. Storage is bounded.
// Past the soft limit only Note Offs get in.
//
// Not covered: MIDI passed through shared state.
// That includes MIDI Clips, ScaleFit and MIDI Splitter.
struct MidiDelayLine
{
    // Each key is uid << 32 | midiChannelIndex.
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

    // False if there was no room.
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

    // Feeds `source`, appends events due this block to `out`.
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
    // Matches paths across plans, so contents carry over.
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

// Scheduling unit: one node or a fused linear chain.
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

    // The churn test checks no plans leak.
    static int liveCount() noexcept { return instances().load (std::memory_order_relaxed); }

    double sampleRate = 0.0;
    int blockSize = 0;
    int latencySamples = 0;
    int outputLatencySamples = 0;   // audio outputs only, without other sinks

    std::vector<PlanNode> nodes;            // JUCE's serial order
    std::vector<PlanPin> pins;
    std::vector<PlanSource> sources;
    std::vector<PlanMidiSource> midiSources;
    std::vector<DelayLine> delayLines;      // sorted by key
    std::vector<MidiDelayLine> midiDelayLines;   // sorted by key
    std::vector<std::pair<std::uint32_t, int>> nodeIndexByUid;   // sorted by uid
    juce::AudioBuffer<float> scratch;       // one channel per node with delayed fan-in

    std::vector<PlanTask> tasks;            // valid topological order
    std::vector<int> taskNodes;
    std::vector<int> successors;
    std::vector<int> initialReady;          // tasks with no predecessor, by priority
    std::unique_ptr<std::atomic<int>[]> pending;
    std::unique_ptr<std::atomic<float>[]> cost;   // per task, microseconds, moving average
    std::unique_ptr<std::atomic<float>[]> nodeCost;   // per node, same average, diagnostics only

    // Audio thread scratch, one float per task.
    std::vector<float> pathScratch;

    std::vector<int> audioOutNodes;         // JUCE order: the pass sums them in this order
    std::vector<int> midiOutNodes;
    int numAudioThreadOnlyTasks = 0;

    // Phased only with both fine and other nodes.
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
