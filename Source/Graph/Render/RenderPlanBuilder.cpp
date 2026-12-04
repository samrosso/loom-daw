#include "RenderPlanBuilder.h"

#include "LatencyAlignedSink.h"
#include "RenderOrderingGroup.h"

#include <algorithm>
#include <map>
#include <unordered_map>

namespace loom::render
{

namespace
{
    using Graph = juce::AudioProcessorGraph;
    using NodeAndChannel = Graph::NodeAndChannel;
    constexpr int midiChannel = Graph::midiChannelIndex;

    // The graph's connections, indexed the ways the builder needs them.
    // Source lists are kept in std::set order (node uid, then channel), the
    // order JUCE's Connections hands them to its own builder.
    struct Topology
    {
        explicit Topology (const Graph& graph) : nodes (graph.getNodes())
        {
            const int n = nodes.size();
            indexOf.reserve ((size_t) n);
            for (int i = 0; i < n; ++i)
                indexOf[nodes.getUnchecked (i)->nodeID.uid] = i;

            sourceNodes.resize ((size_t) n);

            for (const auto& c : graph.getConnections())
            {
                const auto s = indexOf.find (c.source.nodeID.uid);
                const auto d = indexOf.find (c.destination.nodeID.uid);
                if (s == indexOf.end() || d == indexOf.end())
                    continue;

                sourcesFor[c.destination].push_back (c.source);
                destinationsFor[c.source].push_back (c.destination);

                if (s->second != d->second)
                    sourceNodes[(size_t) d->second].push_back (s->second);
            }

            for (auto& [pin, list] : sourcesFor)
                std::sort (list.begin(), list.end());

            for (auto& list : sourceNodes)
            {
                std::sort (list.begin(), list.end());
                list.erase (std::unique (list.begin(), list.end()), list.end());
            }
        }

        [[nodiscard]] int index (Graph::NodeID id) const
        {
            const auto it = indexOf.find (id.uid);
            return it != indexOf.end() ? it->second : -1;
        }

        [[nodiscard]] const std::vector<NodeAndChannel>& sourcesOf (NodeAndChannel pin) const
        {
            static const std::vector<NodeAndChannel> none;
            const auto it = sourcesFor.find (pin);
            return it != sourcesFor.end() ? it->second : none;
        }

        const juce::ReferenceCountedArray<Graph::Node>& nodes;
        std::unordered_map<std::uint32_t, int> indexOf;
        std::map<NodeAndChannel, std::vector<NodeAndChannel>> sourcesFor;
        std::map<NodeAndChannel, std::vector<NodeAndChannel>> destinationsFor;
        std::vector<std::vector<int>> sourceNodes;
    };

    // Every node's full ancestor set as a bitset row, via an iterative
    // post-order walk (a deep serial chain would overflow a recursive one).
    std::vector<std::uint64_t> computeAncestors (const Topology& topo, int& wordsPerRow)
    {
        const int n = topo.nodes.size();
        wordsPerRow = juce::jmax (1, (n + 63) / 64);
        std::vector<std::uint64_t> bits ((size_t) n * (size_t) wordsPerRow, 0);
        std::vector<char> state ((size_t) n, 0);   // 0 new, 1 on stack, 2 done
        std::vector<std::pair<int, size_t>> stack;

        for (int root = 0; root < n; ++root)
        {
            if (state[(size_t) root] != 0)
                continue;

            stack.push_back ({ root, 0 });
            state[(size_t) root] = 1;

            while (! stack.empty())
            {
                auto& [node, next] = stack.back();
                const auto& parents = topo.sourceNodes[(size_t) node];

                if (next < parents.size())
                {
                    const int parent = parents[next++];
                    if (state[(size_t) parent] == 0)
                    {
                        state[(size_t) parent] = 1;
                        stack.push_back ({ parent, 0 });
                    }
                    continue;
                }

                auto* row = bits.data() + (size_t) node * (size_t) wordsPerRow;
                for (const int parent : parents)
                {
                    if (state[(size_t) parent] != 2)
                        continue;   // only possible on a cycle, which the graph never holds

                    const auto* parentRow = bits.data() + (size_t) parent * (size_t) wordsPerRow;
                    for (int w = 0; w < wordsPerRow; ++w)
                        row[w] |= parentRow[w];
                    row[parent / 64] |= (std::uint64_t) 1 << (parent % 64);
                }

                state[(size_t) node] = 2;
                stack.pop_back();
            }
        }

        return bits;
    }

    // RenderSequenceBuilder::createOrderedNodeList: walk the nodes in id
    // order, inserting each before the first already-placed node that has
    // it as an ancestor.
    std::vector<int> orderNodes (const Topology& topo)
    {
        int words = 0;
        const auto ancestors = computeAncestors (topo, words);
        const int n = topo.nodes.size();

        std::vector<int> order;
        order.reserve ((size_t) n);

        for (int i = 0; i < n; ++i)
        {
            const auto word = (size_t) (i / 64);
            const auto mask = (std::uint64_t) 1 << (i % 64);

            size_t at = 0;
            while (at < order.size()
                   && (ancestors[(size_t) order[at] * (size_t) words + word] & mask) == 0)
                ++at;

            order.insert (order.begin() + (std::ptrdiff_t) at, i);
        }

        return order;
    }

    IoKind ioKindOf (const juce::AudioProcessor* p)
    {
        using IO = Graph::AudioGraphIOProcessor;
        if (const auto* io = dynamic_cast<const IO*> (p))
        {
            switch (io->getType())
            {
                case IO::audioInputNode:  return IoKind::audioIn;
                case IO::audioOutputNode: return IoKind::audioOut;
                case IO::midiInputNode:   return IoKind::midiIn;
                case IO::midiOutputNode:  return IoKind::midiOut;
            }
        }
        return IoKind::none;
    }

    struct PendingDelay
    {
        std::uint64_t destKey = 0, sourceKey = 0;
        int delay = 0;
    };
}

std::vector<int> RenderPlanBuilder::juceOrder (const juce::AudioProcessorGraph& graph)
{
    return orderNodes (Topology (graph));
}

std::unique_ptr<RenderPlan> RenderPlanBuilder::build (const juce::AudioProcessorGraph& graph, const Options& options)
{
    const Topology topo (graph);
    const int n = topo.nodes.size();
    const auto order = orderNodes (topo);

    std::vector<int> position ((size_t) n, 0);
    for (int step = 0; step < n; ++step)
        position[(size_t) order[(size_t) step]] = step;

    auto plan = std::make_unique<RenderPlan>();
    plan->sampleRate = options.sampleRate;
    plan->blockSize = juce::jmax (1, options.blockSize);
    plan->nodes.resize ((size_t) n);

    // Graph index -> plan index is just the serial position.
    const auto processorAt = [&] (int graphIndex) { return topo.nodes.getUnchecked (graphIndex)->getProcessor(); };

    const auto isRenderedAudio = [&] (NodeAndChannel src, int step)
    {
        const int g = topo.index (src.nodeID);
        return g >= 0 && position[(size_t) g] < step
               && src.channelIndex < processorAt (g)->getTotalNumOutputChannels();
    };

    const auto isRenderedMidi = [&] (NodeAndChannel src, int step)
    {
        const int g = topo.index (src.nodeID);
        return g >= 0 && position[(size_t) g] < step && processorAt (g)->producesMidi();
    };

    // RenderSequenceBuilder::isBufferNeededLater.
    const auto neededLater = [&] (int step, int ignoreChannel, NodeAndChannel output)
    {
        const auto it = topo.destinationsFor.find (output);
        if (it == topo.destinationsFor.end())
            return false;

        for (const auto& dest : it->second)
        {
            const int g = topo.index (dest.nodeID);
            if (g < 0)
                continue;
            const int p = position[(size_t) g];
            if (p > step || (p == step && dest.channelIndex != ignoreChannel))
                return true;
        }
        return false;
    };

    std::vector<int> nodeLatency ((size_t) n, 0);   // by graph index; 0 until rendered, as JUCE's map
    std::vector<int> inputLatencyByStep ((size_t) n, 0);
    std::vector<PendingDelay> pendingDelays;
    std::vector<PendingDelay> pendingMidiDelays;
    int scratchChannels = 0;

    for (int step = 0; step < n; ++step)
    {
        const int g = order[(size_t) step];
        const Graph::Node::Ptr graphNode = topo.nodes.getUnchecked (g);
        auto* processor = graphNode->getProcessor();
        auto& pn = plan->nodes[(size_t) step];

        pn.node = graphNode;
        pn.processor = processor;
        pn.uid = graphNode->nodeID.uid;
        pn.io = ioKindOf (processor);
        pn.numIns = processor->getTotalNumInputChannels();
        pn.numOuts = processor->getTotalNumOutputChannels();
        pn.viewChannels = (pn.numIns == 0 && pn.numOuts == 0) ? 0 : juce::jmax (1, pn.numIns, pn.numOuts);

        int maxInputLatency = 0;
        for (const int src : topo.sourceNodes[(size_t) g])
            maxInputLatency = juce::jmax (maxInputLatency, nodeLatency[(size_t) src]);

        bool needsScratch = false;

        const auto addSource = [&] (NodeAndChannel src, int inputChannel, bool addPath)
        {
            const int srcGraph = topo.index (src.nodeID);
            PlanSource ps;
            ps.node = position[(size_t) srcGraph];
            ps.channel = src.channelIndex;

            const int srcLatency = nodeLatency[(size_t) srcGraph];
            if (srcLatency < maxInputLatency)
            {
                ps.delayLine = (int) pendingDelays.size();
                pendingDelays.push_back ({ ((std::uint64_t) pn.uid << 32) | (std::uint32_t) inputChannel,
                                           ((std::uint64_t) src.nodeID.uid << 32) | (std::uint32_t) src.channelIndex,
                                           maxInputLatency - srcLatency });
                needsScratch |= addPath;
            }
            plan->sources.push_back (ps);
        };

        // Audio pins: RenderSequenceBuilder::findBufferForInputAudioChannel.
        pn.pinBegin = (int) plan->pins.size();
        for (int ch = 0; ch < pn.numIns; ++ch)
        {
            PlanPin pin;
            pin.sourceBegin = (int) plan->sources.size();
            const auto& srcs = topo.sourcesOf (NodeAndChannel { graphNode->nodeID, ch });

            if (srcs.size() == 1)
            {
                if (isRenderedAudio (srcs.front(), step))
                {
                    pin.cleared = false;
                    addSource (srcs.front(), ch, false);
                }
            }
            else if (srcs.size() > 1)
            {
                int reuse = -1;
                for (size_t i = 0; i < srcs.size() && reuse < 0; ++i)
                    if (isRenderedAudio (srcs[i], step) && ! neededLater (step, ch, srcs[i]))
                        reuse = (int) i;

                int first = reuse;
                if (first < 0)
                {
                    first = 0;   // JUCE copies the first source, or clears if it is missing
                    pin.cleared = ! isRenderedAudio (srcs.front(), step);
                }
                else
                {
                    pin.cleared = false;
                }

                if (! pin.cleared)
                    addSource (srcs[(size_t) first], ch, false);

                for (size_t i = 0; i < srcs.size(); ++i)
                    if ((int) i != first && isRenderedAudio (srcs[i], step))
                        addSource (srcs[i], ch, true);
            }

            pin.sourceCount = (int) plan->sources.size() - pin.sourceBegin;
            plan->pins.push_back (pin);
        }

        if (needsScratch)
            pn.scratchChannel = scratchChannels++;

        // MIDI: RenderSequenceBuilder::findBufferForInputMidiChannel.
        pn.midiBegin = (int) plan->midiSources.size();
        {
            const auto& srcs = topo.sourcesOf (NodeAndChannel { graphNode->nodeID, midiChannel });
            const auto addMidi = [&] (NodeAndChannel src, bool allEvents)
            {
                const int srcGraph = topo.index (src.nodeID);
                PlanMidiSource ms { position[(size_t) srcGraph], allEvents, -1 };

                // MIDI PDC, see MidiDelayLine: the same alignment rule the
                // audio sources above get.
                const int srcLatency = nodeLatency[(size_t) srcGraph];
                if (options.compensateMidiLatency && srcLatency < maxInputLatency)
                {
                    ms.delayLine = (int) pendingMidiDelays.size();
                    pendingMidiDelays.push_back ({ ((std::uint64_t) pn.uid << 32) | (std::uint32_t) midiChannel,
                                                   ((std::uint64_t) src.nodeID.uid << 32) | (std::uint32_t) midiChannel,
                                                   maxInputLatency - srcLatency });
                }
                plan->midiSources.push_back (ms);
            };

            if (srcs.size() == 1)
            {
                if (isRenderedMidi (srcs.front(), step))
                    addMidi (srcs.front(), true);
            }
            else if (srcs.size() > 1)
            {
                int reuse = -1;
                for (size_t i = 0; i < srcs.size() && reuse < 0; ++i)
                    if (isRenderedMidi (srcs[i], step) && ! neededLater (step, midiChannel, srcs[i]))
                        reuse = (int) i;

                const int first = reuse >= 0 ? reuse : 0;
                if (isRenderedMidi (srcs[(size_t) first], step))
                    addMidi (srcs[(size_t) first], true);

                for (size_t i = 0; i < srcs.size(); ++i)
                    if ((int) i != first && isRenderedMidi (srcs[i], step))
                        addMidi (srcs[i], false);
            }
        }
        pn.midiCount = (int) plan->midiSources.size() - pn.midiBegin;

        inputLatencyByStep[(size_t) step] = maxInputLatency;
        const int thisLatency = maxInputLatency + processor->getLatencySamples();
        nodeLatency[(size_t) g] = thisLatency;
        if (pn.numOuts == 0)
            plan->latencySamples = juce::jmax (plan->latencySamples, thisLatency);

        pn.audio.setSize (juce::jmax (1, pn.numIns, pn.numOuts), plan->blockSize);
        pn.audio.clear();
        pn.midi.ensureSize (2048);
        pn.carriedMidi.ensureSize (1024);

        pn.channels.resize ((size_t) pn.audio.getNumChannels());
        for (int ch = 0; ch < pn.audio.getNumChannels(); ++ch)
            pn.channels[(size_t) ch] = pn.audio.getWritePointer (ch);

        // In-place reuse: a single-source pin whose source channel has no
        // other destination at all takes over the source's memory.
        for (int ch = 0; ch < pn.numIns; ++ch)
        {
            auto& pin = plan->pins[(size_t) (pn.pinBegin + ch)];
            if (pin.cleared || pin.sourceCount != 1)
                continue;

            const auto& s = plan->sources[(size_t) pin.sourceBegin];
            auto& src = plan->nodes[(size_t) s.node];
            const auto dests = topo.destinationsFor.find (NodeAndChannel { src.node->nodeID, s.channel });
            if (dests == topo.destinationsFor.end() || dests->second.size() != 1)
                continue;

            pin.aliased = true;
            pn.channels[(size_t) ch] = src.channels[(size_t) s.channel];
        }

        if (pn.io == IoKind::audioOut)
            plan->audioOutNodes.push_back (step);
        else if (pn.io == IoKind::midiOut)
            plan->midiOutNodes.push_back (step);
    }

    // Delay lines, sorted by key so adoption can match them against the
    // previous plan's with one merge pass.
    {
        std::vector<int> perm (pendingDelays.size());
        for (size_t i = 0; i < perm.size(); ++i)
            perm[i] = (int) i;

        std::sort (perm.begin(), perm.end(), [&] (int a, int b)
        {
            const auto& x = pendingDelays[(size_t) a];
            const auto& y = pendingDelays[(size_t) b];
            return x.destKey != y.destKey ? x.destKey < y.destKey : x.sourceKey < y.sourceKey;
        });

        std::vector<int> remap (pendingDelays.size());
        plan->delayLines.resize (pendingDelays.size());
        for (size_t i = 0; i < perm.size(); ++i)
        {
            const auto& src = pendingDelays[(size_t) perm[i]];
            auto& line = plan->delayLines[i];
            line.destKey = src.destKey;
            line.sourceKey = src.sourceKey;
            line.delay = src.delay;
            line.ring.assign ((size_t) src.delay + 1, 0.0f);
            line.reset();
            remap[(size_t) perm[i]] = (int) i;
        }

        for (auto& s : plan->sources)
            if (s.delayLine >= 0)
                s.delayLine = remap[(size_t) s.delayLine];
    }

    // MIDI delay lines, sorted the same way for the same reason.
    {
        std::vector<int> perm (pendingMidiDelays.size());
        for (size_t i = 0; i < perm.size(); ++i)
            perm[i] = (int) i;

        std::sort (perm.begin(), perm.end(), [&] (int a, int b)
        {
            const auto& x = pendingMidiDelays[(size_t) a];
            const auto& y = pendingMidiDelays[(size_t) b];
            return x.destKey != y.destKey ? x.destKey < y.destKey : x.sourceKey < y.sourceKey;
        });

        std::vector<int> remap (pendingMidiDelays.size());
        plan->midiDelayLines.resize (pendingMidiDelays.size());
        for (size_t i = 0; i < perm.size(); ++i)
        {
            const auto& src = pendingMidiDelays[(size_t) perm[i]];
            auto& line = plan->midiDelayLines[i];
            line.destKey = src.destKey;
            line.sourceKey = src.sourceKey;
            line.prepare (src.delay);
            remap[(size_t) perm[i]] = (int) i;
        }

        for (auto& ms : plan->midiSources)
            if (ms.delayLine >= 0)
                ms.delayLine = remap[(size_t) ms.delayLine];
    }

    // For carrying a vanished MIDI delay line's events to its destination.
    plan->nodeIndexByUid.reserve ((size_t) n);
    for (int step = 0; step < n; ++step)
        plan->nodeIndexByUid.push_back ({ plan->nodes[(size_t) step].uid, step });
    std::sort (plan->nodeIndexByUid.begin(), plan->nodeIndexByUid.end());

    plan->scratch.setSize (juce::jmax (1, scratchChannels), plan->blockSize);
    plan->scratch.clear();

    // Dependencies, in plan (serial) indices. Every connection orders its
    // two ends; every RenderOrderingGroup chains its members in serial order.
    std::vector<std::vector<int>> preds ((size_t) n), succs ((size_t) n);
    {
        // A backward edge exists only on a cycle GraphModel failed to stop.
        // The serial render never reads such a source (isRenderedAudio and
        // isRenderedMidi need it earlier in the order), and as a dependency
        // its counter would never reach zero: the worker pool would wait on
        // it forever, hanging the audio thread. So it orders nothing.
        const auto addEdge = [&] (int from, int to)
        {
            if (from >= to)
                return;
            succs[(size_t) from].push_back (to);
            preds[(size_t) to].push_back (from);
        };

        for (int g = 0; g < n; ++g)
            for (const int src : topo.sourceNodes[(size_t) g])
                addEdge (position[(size_t) src], position[(size_t) g]);

        std::map<const void*, std::vector<int>> groups;
        for (int step = 0; step < n; ++step)
            if (const auto* member = dynamic_cast<const RenderOrderingGroup*> (plan->nodes[(size_t) step].processor))
                if (const auto* token = member->getRenderOrderingGroup())
                    groups[token].push_back (step);

        for (auto& [token, members] : groups)
            for (size_t i = 1; i < members.size(); ++i)
                addEdge (members[i - 1], members[i]);   // already in serial order

        for (auto* lists : { &preds, &succs })
            for (auto& list : *lists)
            {
                std::sort (list.begin(), list.end());
                list.erase (std::unique (list.begin(), list.end()), list.end());
            }
    }

    // Phases (RenderPhase). A node is fine when it has a sub-block node at
    // or above it AND at or below it, so everything wedged between two
    // sub-block nodes renders with them. That makes every edge go pre ->
    // anything, fine -> fine or post, post -> post: each phase only reads
    // phases already rendered. A family or ordering group split across
    // phases is pulled whole into fine and the closure rerun; seeds only
    // grow, so this ends.
    if (options.subBlockFamilies != nullptr && ! options.subBlockFamilies->empty())
    {
        const auto familyKey = [&] (int step)
        {
            const auto uid = plan->nodes[(size_t) step].uid;
            return options.familyOf != nullptr ? options.familyOf (uid) : uid;
        };

        std::vector<std::vector<int>> families;
        {
            std::map<std::uint32_t, std::vector<int>> byKey;
            std::map<const void*, std::vector<int>> byToken;
            for (int step = 0; step < n; ++step)
            {
                if (plan->nodes[(size_t) step].io != IoKind::none)
                    continue;
                if (const auto key = familyKey (step); key != 0)
                    byKey[key].push_back (step);
                if (const auto* member = dynamic_cast<const RenderOrderingGroup*> (plan->nodes[(size_t) step].processor))
                    if (const auto* token = member->getRenderOrderingGroup())
                        byToken[token].push_back (step);
            }
            for (auto& [key, members] : byKey)
                if (members.size() > 1)
                    families.push_back (std::move (members));
            for (auto& [token, members] : byToken)
                if (members.size() > 1)
                    families.push_back (std::move (members));
        }

        std::vector<char> seed ((size_t) n, 0), above ((size_t) n, 0), below ((size_t) n, 0);
        for (int step = 0; step < n; ++step)
            seed[(size_t) step] = plan->nodes[(size_t) step].io == IoKind::none
                                  && options.subBlockFamilies->count (familyKey (step)) > 0;

        const auto isFine = [&] (int step) { return above[(size_t) step] != 0 && below[(size_t) step] != 0; };

        for (;;)
        {
            // Serial order is topological for preds and succs alike.
            for (int step = 0; step < n; ++step)
            {
                char a = seed[(size_t) step];
                for (const int p : preds[(size_t) step])
                    a |= above[(size_t) p];
                above[(size_t) step] = a;
            }
            for (int step = n; --step >= 0;)
            {
                char b = seed[(size_t) step];
                for (const int s : succs[(size_t) step])
                    b |= below[(size_t) s];
                below[(size_t) step] = b;
            }

            bool grew = false;
            for (const auto& members : families)
            {
                const bool anyFine = std::any_of (members.begin(), members.end(), isFine);
                if (! anyFine)
                    continue;
                for (const int m : members)
                    if (! isFine (m))
                    {
                        seed[(size_t) m] = 1;
                        grew = true;
                    }
            }
            if (! grew)
                break;
        }

        bool anyFine = false, anyCoarse = false;
        for (int step = 0; step < n; ++step)
        {
            auto& pn = plan->nodes[(size_t) step];
            pn.phase = isFine (step) ? RenderPhase::fine : (above[(size_t) step] != 0 ? RenderPhase::post : RenderPhase::pre);
            anyFine |= pn.phase == RenderPhase::fine;
            anyCoarse |= pn.phase != RenderPhase::fine && pn.io == IoKind::none;
        }
        plan->phased = anyFine && anyCoarse;

        if (plan->phased)
        {
            for (int step = 0; step < n; ++step)
            {
                auto& pn = plan->nodes[(size_t) step];
                for (int k = 0; k < pn.midiCount; ++k)
                {
                    const auto& ms = plan->midiSources[(size_t) (pn.midiBegin + k)];
                    auto& src = plan->nodes[(size_t) ms.node];
                    if (src.phase == RenderPhase::fine && pn.phase == RenderPhase::post)
                        src.accumulateMidi = true;
                    if (src.phase == RenderPhase::pre && pn.phase == RenderPhase::fine && ms.delayLine >= 0)
                        pn.midiSlice.ensureSize (2048);
                }
            }
            for (auto& pn : plan->nodes)
                if (pn.accumulateMidi)
                    pn.midiAccum.ensureSize (8192);
        }
        else
        {
            for (auto& pn : plan->nodes)
                pn.phase = RenderPhase::pre;
        }
    }

    const auto isAudioThreadOnly = [&] (int step)
    {
        return options.audioThreadOnly != nullptr
               && options.audioThreadOnly->count (plan->nodes[(size_t) step].uid) > 0;
    };

    // Tasks. Visiting in serial order means a chain's head is always met
    // before its members (an edge always points forward), so each task's
    // nodes are a contiguous chain and tasks come out in a valid serial
    // order: a task's external inputs all enter at its head and its
    // external outputs all leave from its tail.
    std::vector<int> taskOf ((size_t) n, -1);
    for (int step = 0; step < n; ++step)
    {
        if (taskOf[(size_t) step] >= 0)
            continue;

        const int task = (int) plan->tasks.size();
        PlanTask t;
        t.nodeBegin = (int) plan->taskNodes.size();
        t.audioThreadOnly = isAudioThreadOnly (step);
        t.phase = plan->nodes[(size_t) step].phase;
        t.key = plan->nodes[(size_t) step].uid;

        int current = step;
        for (;;)
        {
            taskOf[(size_t) current] = task;
            plan->taskNodes.push_back (current);
            plan->nodes[(size_t) current].task = task;

            if (! options.fuseChains || succs[(size_t) current].size() != 1)
                break;

            const int next = succs[(size_t) current].front();
            if (preds[(size_t) next].size() != 1 || taskOf[(size_t) next] >= 0
                || isAudioThreadOnly (next) != t.audioThreadOnly
                || plan->nodes[(size_t) next].phase != t.phase)
                break;

            current = next;
        }

        t.nodeCount = (int) plan->taskNodes.size() - t.nodeBegin;
        plan->tasks.push_back (t);
    }

    const int numTasks = (int) plan->tasks.size();
    std::vector<std::vector<int>> taskSuccs ((size_t) numTasks);
    for (int from = 0; from < n; ++from)
        for (const int to : succs[(size_t) from])
            if (taskOf[(size_t) from] != taskOf[(size_t) to])
                taskSuccs[(size_t) taskOf[(size_t) from]].push_back (taskOf[(size_t) to]);

    for (auto& list : taskSuccs)
    {
        std::sort (list.begin(), list.end());
        list.erase (std::unique (list.begin(), list.end()), list.end());
    }

    plan->pathScratch.assign ((size_t) juce::jmax (1, numTasks), 0.0f);
    plan->pending = std::make_unique<std::atomic<int>[]> ((size_t) juce::jmax (1, numTasks));
    plan->cost = std::make_unique<std::atomic<float>[]> ((size_t) juce::jmax (1, numTasks));
    plan->nodeCost = std::make_unique<std::atomic<float>[]> (juce::jmax<size_t> (1, plan->nodes.size()));
    for (size_t i = 0; i < plan->nodes.size(); ++i)
        plan->nodeCost[i].store (0.0f, std::memory_order_relaxed);

    for (int t = 0; t < numTasks; ++t)
    {
        auto& task = plan->tasks[(size_t) t];
        task.succBegin = (int) plan->successors.size();
        task.succCount = (int) taskSuccs[(size_t) t].size();
        for (const int s : taskSuccs[(size_t) t])
        {
            plan->successors.push_back (s);
            ++plan->tasks[(size_t) s].initialPending;
        }

        float cost = 1.0f;   // microseconds; a guess until the first measured pass
        if (options.previousCosts != nullptr)
        {
            const auto& prev = *options.previousCosts;
            const auto it = std::lower_bound (prev.begin(), prev.end(), task.key,
                                              [] (const auto& entry, std::uint32_t key) { return entry.first < key; });
            if (it != prev.end() && it->first == task.key)
                cost = it->second;
        }
        plan->cost[(size_t) t].store (cost, std::memory_order_relaxed);

        if (task.audioThreadOnly)
            ++plan->numAudioThreadOnlyTasks;
        ++plan->phaseTaskCount[(int) task.phase];
    }

    for (int t = numTasks; --t >= 0;)
    {
        auto& task = plan->tasks[(size_t) t];
        float downstream = 0.0f;
        for (int i = 0; i < task.succCount; ++i)
            downstream = juce::jmax (downstream, plan->tasks[(size_t) plan->successors[(size_t) (task.succBegin + i)]].priority);
        task.priority = plan->cost[(size_t) t].load (std::memory_order_relaxed) + downstream;
    }

    for (int t = 0; t < numTasks; ++t)
    {
        plan->pending[(size_t) t].store (plan->tasks[(size_t) t].initialPending, std::memory_order_relaxed);
        if (plan->tasks[(size_t) t].initialPending == 0)
            plan->initialReady.push_back (t);
    }

    std::stable_sort (plan->initialReady.begin(), plan->initialReady.end(), [&] (int a, int b)
    {
        return plan->tasks[(size_t) a].priority > plan->tasks[(size_t) b].priority;
    });

    // Only now is the plan's total latency known. See LatencyAlignedSink.
    for (int step = 0; step < n; ++step)
        if (auto* sink = dynamic_cast<LatencyAlignedSink*> (plan->nodes[(size_t) step].processor))
            sink->setPlanLatency (plan->latencySamples, inputLatencyByStep[(size_t) step]);

    return plan;
}

} // namespace loom::render
