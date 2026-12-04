# Loom — technical specification & build guide

This document is written to be worked from directly, by a coding agent or
a human holding itself to the same discipline. Sections 1–7 are reference
material: exact data shapes, the JUCE APIs each piece is built on, and
component responsibilities. **Section 8 is the actual build order** — a
sequence of small, independently-verifiable milestones with explicit
acceptance criteria. Work through it top to bottom; don't start the next
milestone until the current one's criteria are met.

Where this document is silent or ambiguous, prefer whatever keeps the
audio thread simplest and most real-time-safe, implement that, and leave
a `// DESIGN NOTE: ...` comment explaining the choice — don't silently
guess and move on, and don't stop and ask unless the ambiguity actually
blocks progress.

---

## 1. Project overview & non-goals

Loom is a node-based desktop DAW. Every track, instrument, effect, send,
and modulation source is a node in a graph — there's no fixed channel-strip
model forcing a linear signal chain. **The entire backend is C++, built on
JUCE.** The UI is still built with web technologies (React + TypeScript),
rendered inside JUCE's native `WebBrowserComponent` rather than a separate
shell like Tauri — see §6.

This supersedes the earlier Rust-core design. That version split the
system across Rust and C++ specifically to get compile-time concurrency
safety in the graph engine while still getting mature plugin hosting from
JUCE. Once JUCE is the plugin-hosting foundation regardless, the calculus
changes: `juce::AudioProcessorGraph`, `juce::AudioDeviceManager`, and
`juce::WebBrowserComponent` cover most of what the Rust crates were built
to do, and running one language end to end removes an entire cross-process
bridge, a schema-codegen step, and a second build system. That's a real
simplification and it's a proven shape — Tracktion Waveform is built this
way. The one tradeoff worth naming plainly: the graph-compiler/real-time
handoff code is exactly the class of concurrent code where Rust's ownership
model catches mistakes at compile time that C++ won't catch until a rare,
hard-to-reproduce runtime glitch. Going all-C++ means that safety net is
gone — §5.2's real-time-safety rules and the testing approach in §2.3 are
what carry that weight instead. Worth being honest about that trade rather
than pretending it disappeared.

**Non-goals for v1** — deliberately short, to keep early milestones scoped:

- No mobile or browser-hosted version — desktop only.
- No real-time multi-user collaboration.
- No AAX (Pro Tools) support, and no legacy VST2 — VST3 and CLAP only.
- No built-in mastering/loudness-normalization suite.
- No video/picture sync.
- No cloud project storage — local project files only.
- No embedded DSP scripting language — plugins are the extensibility
  mechanism; built-in nodes are native code.

---

## 2. Project layout & foundational decisions

```
loom/
  Source/
    App/                # JUCE Application, MainComponent, WebView bridge
    Graph/                # GraphModel, topology validation, FeedbackDelayProcessor
    Nodes/                 # built-in AudioProcessor node types (Gain, Pan, Mixer, …)
    PluginHosting/          # AudioPluginFormatManager setup, VST3/AU/CLAP, editor windows
    Persistence/             # ValueTree save/load
  ThirdParty/
    JUCE/                    # JUCE framework (submodule)
    clap-headers/             # or a CLAP AudioPluginFormat wrapper — see §2.2
  ui/                          # React + TypeScript frontend (Vite)
  CMakeLists.txt
```

### 2.1 Why one process, in-process plugin hosting, by default

The default architecture loads and runs plugins in the same process as
everything else, via `juce::AudioPluginFormatManager` feeding nodes
directly into `juce::AudioProcessorGraph`. This is the standard JUCE
pattern and what most JUCE-based hosts do — it's simpler, has less
latency, and needs no IPC at all for the common case.

The one place this still needs a safety net: **plugin scanning.**
Identifying and validating an unknown plugin binary is exactly when a
badly-behaved plugin is most likely to crash, and a crash during startup
scanning shouldn't be able to take the whole app down before it's even
opened a project. Handle this the way JUCE's own `AudioPluginHost` example
app does: the main process re-execs itself with a `--scan-plugin <path>
<format>` flag, and that child process scans exactly one plugin in
isolation. If it crashes, only the scanner dies; the result (or the
absence of one) tells the main process to mark that plugin unusable.

Full out-of-process isolation for *real-time* hosting — so a plugin
crashing mid-session only kills that one node instead of the app — is
deliberately **not** part of the default architecture. It's real
complexity (a second process, an IPC control channel, a shared-memory
audio ring) and it's only worth paying for once the simpler path is
proven. It's kept as an explicit, optional milestone (§8, M9) rather than
designed away — see that milestone for the approach, which reuses
`juce::ChildProcessCoordinator`/`ChildProcessWorker` instead of anything
bespoke.

### 2.2 The one real risk: CLAP hosting

JUCE's VST3 and AU hosting (`VST3PluginFormat`, `AudioUnitPluginFormat`,
both part of `addDefaultFormats()`) are mature and official — this is
exactly the risk that going all-JUCE was meant to retire, and it does.

**CLAP hosting is a different story, and going all-JUCE does not retire
this risk — it just relocates it.** As of JUCE's own public roadmap, JUCE
9 is planned to add the ability to *author* CLAP plugins; hosting them is
not on that roadmap. There is no official `CLAPPluginFormat`. What exists:
an unofficial, openly alpha-quality third-party module
(`juce_clap_hosting`) that subclasses `juce::AudioPluginFormat` the same
way an official one would, giving it access to a plain C header (CLAP has
no SDK to speak of — it's just `clap-headers`), which makes hand-rolling a
thin host wrapper genuinely tractable if the alpha module isn't trustworthy
enough to ship.

Treat this exactly the way the earlier Rust-based design treated young
plugin-hosting crates: budget real time for it, don't assume drop-in
maturity, and don't let it block everything else. Concretely: **VST3 is
the plugin format for the MVP plugin milestone (M5); CLAP is its own,
later milestone (M7)** specifically so the CLAP risk doesn't gate proving
out the rest of the plugin-node design.

### 2.3 Conventions

- **Real-time safety.** Nothing in `AudioProcessorGraph::processBlock` (or
  any node's `processBlock`) allocates, locks, throws, or performs a
  syscall. This applies to built-in nodes and to the plugin-hosting glue
  equally. Parameter and topology changes arriving from the message thread
  go through the normal JUCE-safe paths (`AudioProcessorGraph` handles its
  own internal synchronization for topology edits; still batch rapid edits
  rather than mutating the graph once per intermediate drag frame — same
  principle as debouncing a recompile, just without a manual compiler to
  debounce).
- **Errors.** Prefer `juce::Result` for operations that can fail in an
  expected way (loading a plugin, parsing a project file) over exceptions;
  reserve `jassert`/`jassertfalse` for programmer-error invariants, not
  recoverable conditions. Never let a failure path reach the audio thread
  unhandled — a node that can't produce valid output should output silence
  and report the failure elsewhere.
- **Logging.** `juce::Logger` throughout, one file target configured at
  startup. Plugins misbehave often enough that after-the-fact logs matter
  more here than in typical app code — log plugin load/scan
  failures and crashes with enough context (path, format, node ID) to
  diagnose without reproducing.
- **Testing.** JUCE's built-in `juce::UnitTest` framework for unit tests
  colocated by module. The graph engine additionally needs an *offline*
  deterministic render test — drive `AudioProcessorGraph::processBlock`
  directly with known input buffers and no real audio device, and assert
  output against expected values within a small float tolerance. Manual
  listening is not a CI-safe correctness test; this harness is what
  actually gates changes to the real-time path. Plugin-hosting integration
  tests load small, freely-redistributable open-source VST3/CLAP test
  plugins fetched or built at test time — **never commit plugin binaries
  to the repo.**
- **Commit/PR granularity.** One milestone (or one clearly-scoped part of
  a large one) per unit of work.

### 2.4 Dependency reference

| Purpose | Library / package |
|---|---|
| Application framework | JUCE (target 8.0+; track current as of build time) |
| Build system | CMake ≥ 3.20 |
| VST3 hosting | `juce::VST3PluginFormat` (bundled) |
| AU hosting (macOS) | `juce::AudioUnitPluginFormat` (bundled) |
| CLAP hosting | `clap-headers`, wrapped as a custom `juce::AudioPluginFormat` — see §2.2 |
| Project persistence & undo | `juce::ValueTree` + `juce::UndoManager` (bundled) |
| Out-of-process IPC (deferred, M9) | `juce::ChildProcessCoordinator` / `ChildProcessWorker` (bundled) |
| Node canvas | `@xyflow/react` (React Flow) |
| Frontend framework | React + TypeScript, via Vite |
| Frontend state | `zustand` |
| High-frequency visuals (meters, waveforms) | `pixi.js` on `OffscreenCanvas` in a Worker |
| Styling | Tailwind CSS + Radix UI primitives |
| C++⇄JS bridge helper (frontend side) | `juce-framework-frontend` — not published to the public npm registry; install either as a `file:` dependency pointing at `<juce-checkout>/modules/juce_gui_extra/native/javascript`, or via the `juce-framework-frontend-mirror` package, and confirm which is current when this milestone starts |

JUCE is dual-licensed (AGPLv3 or a paid commercial license) — resolve
which applies to Loom's distribution model before M0; it doesn't block
early scaffolding but will block a release.

*Resolved 2026-12-02:* Loom ships open source under AGPL-3.0-or-later,
using JUCE under its AGPLv3 option. See README.md's Licensing section.

---

## 3. `GraphModel` — node graph & project state

`GraphModel` is a thin metadata and validation layer that owns a
`juce::AudioProcessorGraph` and enforces the rules JUCE's graph doesn't
enforce on its own (§4.2).

```cpp
using NodeId = uint64_t;
using EdgeId = uint64_t;
using PortId = uint32_t;

enum class PortKind { Audio, Midi, Control };   // Control = block-rate
enum class PortDirection { In, Out };            // modulation/automation

struct PortDescriptor
{
    PortId id;
    juce::String name;
    PortKind kind;
    PortDirection direction;
    int channels = 2;   // meaningful for PortKind::Audio only
};

struct ParamDescriptor
{
    uint32_t id;                          // the plugin's own native param id
    juce::String name;
    float defaultValue;
    juce::Range<float> range;
    bool exposed = false;                 // shown as a knob directly on the node
    std::optional<PortId> mappedControlPort;   // set => driven by an incoming
                                                // Control edge instead of the knob
};

enum class NodeKind
{
    Track, Gain, Pan, Mixer, Send, Return, Lfo, Envelope,
    FeedbackDelay,       // see §4.2
    PluginInstance,
    Input, Output
};

struct NodeDescriptor
{
    NodeId id;
    NodeKind kind;
    std::vector<PortDescriptor> ports;
    std::vector<ParamDescriptor> params;
    juce::Point<float> canvasPosition;    // UI concern but stored here so
                                           // layout survives reloads

    // populated only when kind == PluginInstance:
    juce::String pluginIdentifier;
    enum class Format { VST3, AU, CLAP } pluginFormat{};
};

struct Edge
{
    EdgeId id;
    NodeId fromNode; PortId fromPort;
    NodeId toNode;   PortId toPort;
};

class GraphModel
{
public:
    NodeId addNode(NodeDescriptor descriptor);
    void removeNode(NodeId id);

    // Throws GraphError::CycleWithoutFeedbackDelay if the connection would
    // create a cycle not broken by a FeedbackDelay node — see §4.2.
    EdgeId connect(NodeId from, PortId fromPort, NodeId to, PortId toPort);
    void disconnect(EdgeId id);

    void setParam(NodeId id, uint32_t paramId, float value);

private:
    juce::AudioProcessorGraph graph;
    std::unordered_map<NodeId, NodeDescriptor> descriptors;
    std::unordered_map<EdgeId, Edge> edges;

    bool wouldCreateInvalidCycle(NodeId from, NodeId to) const;
};
```

### 3.1 Undo/redo & persistence via `ValueTree`

Rather than a hand-rolled command-pattern stack, use JUCE's own
`juce::ValueTree` + `juce::UndoManager` — they're built to work together,
and the same tree that backs undo/redo is what gets serialized for
project save/load (§7), so there's one representation instead of two.

```cpp
class ProjectState
{
public:
    juce::ValueTree tree { "LoomProject" };
    juce::UndoManager undoManager;

    void addNode(const NodeDescriptor& d)
    {
        juce::ValueTree nodeTree { "Node" };
        nodeTree.setProperty("id", (int64_t) d.id, &undoManager);
        nodeTree.setProperty("kind", (int) d.kind, &undoManager);
        nodeTree.setProperty("x", d.canvasPosition.x, &undoManager);
        nodeTree.setProperty("y", d.canvasPosition.y, &undoManager);
        // ... ports/params as child ValueTrees ...
        tree.appendChild(nodeTree, &undoManager);
    }
};
```

Every `ValueTree` mutation that changes topology should still trigger the
same batched graph update discussed in §2.3 — `ValueTree` gives undo/redo
and serialization for free, it doesn't change the real-time-safety rules
around mutating the live `AudioProcessorGraph`.

If finer-grained control over exactly what's undoable ever becomes
necessary, an explicit command-pattern layer can still be added on top
without discarding this — but don't build that up front; `ValueTree` is
almost certainly enough.

---

## 4. Real-time execution

### 4.1 Audio device I/O

```cpp
class LoomAudioEngine : public juce::AudioIODeviceCallback
{
public:
    explicit LoomAudioEngine(juce::AudioProcessorGraph& g) : graph(g) {}

    void audioDeviceIOCallbackWithContext(
        const float* const* inputChannelData, int numInputChannels,
        float* const* outputChannelData, int numOutputChannels,
        int numSamples, const juce::AudioIODeviceCallbackContext&) override
    {
        juce::AudioBuffer<float> buffer(outputChannelData, numOutputChannels, numSamples);
        juce::MidiBuffer midi;
        graph.processBlock(buffer, midi);
    }

    void audioDeviceAboutToStart(juce::AudioIODevice* device) override
    {
        graph.setPlayConfigDetails(device->getActiveInputChannels().countNumberOfSetBits(),
                                    device->getActiveOutputChannels().countNumberOfSetBits(),
                                    device->getCurrentSampleRate(),
                                    device->getCurrentBufferSizeSamples());
        graph.prepareToPlay(device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples());
    }

    void audioDeviceStopped() override { graph.releaseResources(); }

private:
    juce::AudioProcessorGraph& graph;
};

juce::AudioDeviceManager deviceManager;
deviceManager.initialiseWithDefaultDevices(2, 2);
deviceManager.addAudioCallback(&audioEngine);
```

`AudioProcessorGraph` compiles its own internal render sequence and
manages the message-thread/audio-thread handoff when the topology changes
— there's no need to reimplement the wait-free-swap machinery the earlier
Rust design needed by hand. What Loom still owns on top of that is the
validation in §4.2, which JUCE's graph does not do for you.

### 4.2 Feedback loops — JUCE's graph does not support them

This is the one place JUCE's `AudioProcessorGraph` needs real help: it
does not support cyclic connections. Feeding it a cycle doesn't error
cleanly — connections in the cycle simply stop rendering, or produce
digital noise, depending on the specific shape of the loop. Feedback sends
(a delay return feeding back into itself, a ping-pong aux send) are
legitimate and common in a DAW, so `GraphModel::connect()` must reject or
correctly compensate for them *before* anything reaches
`graph.addConnection()` — never rely on JUCE to catch this.

The rule: a cycle is only valid if it's broken by a `FeedbackDelay` node,
which guarantees at least one block of buffering. `GraphModel::connect()`:

1. Runs Tarjan's algorithm to find strongly-connected components including
   the proposed new edge.
2. If any resulting SCC has more than one node, requires at least one
   `FeedbackDelay` node in it — otherwise throws
   `GraphError::CycleWithoutFeedbackDelay`, which the UI should turn into
   graying out the invalid connection target during drag rather than a
   runtime error the user has to parse.
3. If a `FeedbackDelay` node is present, the cycle can be added to the
   JUCE graph safely: the delay node's one-block buffering means the
   *actual* connection topology handed to `AudioProcessorGraph` is
   effectively acyclic within any single block's render pass.

```cpp
class FeedbackDelayProcessor : public juce::AudioProcessor
{
public:
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        // Emit what was captured last block, then capture this block's
        // input for next time. This is what actually breaks the cycle —
        // downstream nodes this block read data that's one block old,
        // so JUCE's graph never has to render a true cycle in one pass.
        buffer.swapWith(previousBlock);
    }

    // ... getName(), acceptsMidi(), etc. — standard AudioProcessor boilerplate

private:
    juce::AudioBuffer<float> previousBlock;
};
```

---

## 5. Plugin hosting

### 5.1 Format manager & loading

```cpp
juce::AudioPluginFormatManager formatManager;
formatManager.addDefaultFormats();          // VST3, AU (mac) — mature, official
#if LOOM_ENABLE_CLAP
formatManager.addFormat(new ClapPluginFormat());   // see §2.2
#endif

// Loading, off the audio thread:
juce::String errorMessage;
std::unique_ptr<juce::AudioPluginInstance> instance =
    formatManager.createPluginInstance(description, sampleRate, blockSize, errorMessage);

if (instance == nullptr)
{
    // report errorMessage to the UI; node stays unloaded, no crash
}
else
{
    auto* node = graphModel.addPluginNode(std::move(instance));   // wraps
                                                                    // AudioProcessorGraph::addNode()
}
```

### 5.2 Plugin editor — a detached window, not an embedded one

Same UX as before: the node on the canvas is a compact device (§6.2), and
the plugin's actual GUI opens in its own window on demand rather than
living inside the canvas. This is now dramatically simpler than the
cross-process design it replaces — no window-handle IPC, because it's the
same process. It's also one of the best-worn JUCE patterns there is
(essentially what the `AudioPluginHost` example app does):

```cpp
class PluginEditorWindow : public juce::DocumentWindow
{
public:
    PluginEditorWindow(juce::AudioProcessorEditor* editor, std::function<void()> onClosed)
        : juce::DocumentWindow(editor->getName(), juce::Colours::black,
                                juce::DocumentWindow::closeButton)
        , onClosedCallback(std::move(onClosed))
    {
        setContentOwned(editor, true);
        setVisible(true);
    }

    void closeButtonPressed() override
    {
        setVisible(false);
        onClosedCallback();   // lets GraphModel know, so the node's Edit
                               // button can revert even when the user
                               // closed the window directly
    }

private:
    std::function<void()> onClosedCallback;
};
```

`showPluginGui(nodeId)` creates the editor via
`AudioProcessorInstance::createEditorIfNeeded()` and wraps it in a
`PluginEditorWindow` if one isn't already open; `hidePluginGui(nodeId)`
just calls `setVisible(false)` — the plugin keeps processing either way,
same as Ableton's device view. Both push a `plugin-gui-state` event to the
UI (§6.1) so the node's Edit button state is always driven by the actual
window state, not assumed.

### 5.3 Deferred hardening: out-of-process real-time isolation (M9)

Not part of the default architecture (§2.1) — noted here so the shape is
clear if/when it's built. Move a given plugin instance's real-time
processing into a separate `loom-plugin-host` process, coordinated via:

- **Control channel** — `juce::ChildProcessCoordinator` (main process) /
  `juce::ChildProcessWorker` (child process). No schema or codegen step is
  needed here the way the earlier cross-language design required —
  both ends are C++, so they can share the exact same message struct
  definitions from one header.
- **Audio channel** — same shape as before conceptually: a lock-free SPSC
  ring buffer in shared memory, hand-rolled, since this is still
  audio-rate data that a general-purpose IPC message channel isn't suited
  to. Only now it's one language's worth of code to write and keep in
  sync instead of two.

This buys back per-plugin crash isolation at the cost of the added
process and IPC — worth it once the simpler in-process path has proven
the rest of the design, not before.

---

## 6. UI layer

### 6.1 The native ⇄ JS bridge

JUCE 8 added exactly the bridge this needs: `juce::WebBrowserComponent`
wraps the OS's native webview (WebKit on macOS, WebView2/Chromium on
Windows, WebKitGTK on Linux) — functionally the same thing Tauri wraps —
and `WebBrowserComponent::Options` provides bidirectional native↔JS calls.

```cpp
auto options = juce::WebBrowserComponent::Options{}
    .withNativeIntegrationEnabled()
    .withResourceProvider(&assetProvider)   // serves ui/dist, built by Vite —
                                             // no separate dev server needed
    .withNativeFunction("addNode", [this](const juce::Array<juce::var>& args, auto complete) {
        auto id = graphModel.addNode(nodeDescriptorFromVar(args[0]));
        complete(juce::var((int64_t) id));
    })
    .withNativeFunction("connectEdge", [this](const juce::Array<juce::var>& args, auto complete) { /* ... */ })
    .withNativeFunction("loadPlugin", [this](const juce::Array<juce::var>& args, auto complete) { /* ... */ })
    .withNativeFunction("showPluginGui", [this](const juce::Array<juce::var>& args, auto complete) { /* ... */ })
    .withNativeFunction("hidePluginGui", [this](const juce::Array<juce::var>& args, auto complete) { /* ... */ });

webBrowser = std::make_unique<juce::WebBrowserComponent>(options);
```

From the frontend, calling into C++ looks like:

```ts
const nodeId = await window.__JUCE__.backend.addNode({ kind: "Gain", position: [120, 80] });
```

— or through the typed helpers in the `juce-framework-frontend` package
(§2.4), which is the more ergonomic option and worth using once it's
wired up.

For the reverse direction — C++ pushing state to the UI, the equivalent
of the old `app_handle.emit("meter-update", ...)` — JS registers a
listener and C++ pushes to it; confirm the exact current method name on
`WebBrowserComponent` against JUCE's docs when this milestone starts, since
this bridge is newer than the rest of the framework and its API surface
may still be settling. Whatever the exact call, the same event set as
before still applies, throttled to ~30–60 Hz so it never floods the
bridge: `meter-update`, `playhead`, `plugin-crashed`, `plugin-gui-state`.

### 6.2 The plugin node — a device, not a window

Unchanged in spirit from the original design — `PluginInstance` nodes
render as a compact device, the same idea as an Ableton plugin block:

- **Header** — plugin name, vendor, a small VST3/AU/CLAP format badge.
- **Ports** — audio in/out and MIDI in as React Flow handles, taken
  straight from `NodeDescriptor.ports`.
- **Macro strip** — one knob per `ParamDescriptor` where `exposed == true`.
  Dragging a knob calls `setParam`. If the param's `mappedControlPort` has
  an incoming edge, the knob renders read-only/"modulated" instead — the
  value comes from whatever's wired into that Control port, not the drag.
- **"Map parameter" action** — a searchable list built from the plugin's
  full param list; picking one either adds it to the macro strip or, if
  the user wants it externally modulatable, also creates a `Control` input
  port on the node.
- **Edit button** — calls `showPluginGui`/`hidePluginGui`, and reflects
  the `plugin-gui-state` event rather than local component state, so it
  stays correct if the plugin's window is closed from its own titlebar.

React Flow custom node types map 1:1 to `NodeKind` variants; Zustand holds
UI state and subscribes to the events in §6.1; PixiJS on an
`OffscreenCanvas` in a Worker handles meters/waveforms so 60fps visuals
don't compete with the main thread during graph editing.

---

## 7. Persistence

`ProjectState`'s `ValueTree` (§3.1) serializes directly —
`juce::ValueTree::toXmlString()` for a human-diffable format, or
`juce::ValueTree::writeToStream()` for a compact binary one. Per-plugin
state is captured via each `AudioPluginInstance::getStateInformation()`
and stored as a binary blob on that node's `ValueTree` child, restored via
`setStateInformation()` on load — this is standard JUCE plugin-state
handling and needs no bespoke protocol.

---

## 8. Milestones — the actual build order

Each milestone builds only on the ones before it and has explicit
acceptance criteria. Don't start the next milestone until the current
one's are met.

**M0 — Project bootstrap**
CMake + JUCE project that builds and runs an empty `MainComponent` hosting
a `WebBrowserComponent`, loading a blank Vite-built page via
`withResourceProvider`. Resolve the JUCE license question (§2.4) here —
don't let it linger.
*Acceptance:* the app builds and launches on the primary target platform;
the webview shows the placeholder page; a trivial `withNativeFunction` call
round-trips a value from JS to C++ and back.

**M1 — `GraphModel`, no audio yet**
Implement `GraphModel`, `NodeDescriptor`, `Edge`, and `ProjectState`
(`ValueTree`/`UndoManager`) exactly as specified in §3.
*Acceptance:* `juce::UnitTest` coverage for add/remove node,
connect/disconnect, and undo/redo round-trips that restore the prior state
exactly — all against the `ValueTree`, no audio device involved.

**M2 — Node canvas UI, wired to a static graph (no audio)**
React Flow canvas with Gain/Pan/Mixer node types only; `addNode`/
`connectEdge`/etc. wired through the native bridge (§6.1) to `GraphModel`
— visual only, `AudioProcessorGraph` isn't processing yet.
*Acceptance:* a user can drag nodes onto the canvas, wire them, delete
them, and undo/redo, with the visible graph matching a debug dump of the
underlying `ValueTree`.

**M3 — Real audio through native nodes only**
`LoomAudioEngine` (§4.1), `juce::AudioDeviceManager` setup, and Gain/Pan/
Mixer as real `AudioProcessor` node implementations.
*Acceptance:* pressing play produces audible, correctly-gained/panned
output through the system's default device for a sine-wave → Gain →
Output chain; moving the Gain knob in the UI audibly changes level in real
time with no dropout.

**M4 — Feedback-loop validation**
Implement the cycle detection and `FeedbackDelayProcessor` exactly as
specified in §4.2.
*Acceptance:* unit tests cover — a cycle without a `FeedbackDelay` node is
rejected before it ever reaches `AudioProcessorGraph::addConnection()`; a
cycle with one is accepted and audibly/measurably behaves as a one-block
feedback loop (e.g. a simple ping-pong test case behaves as expected
rather than producing noise or silent connections).

**M5 — VST3 plugin hosting + the device node UI**
`AudioPluginFormatManager` with default formats, plugin loading (§5.1),
`PluginEditorWindow` (§5.2), and the full device node UI (§6.2).
*Acceptance:* a VST3 plugin loads, appears as a device node with correct
ports; Edit opens its real native GUI in its own window; adjusting a
mapped parameter in that GUI updates the corresponding macro knob on the
node; closing the plugin's window from its own titlebar correctly reverts
the Edit button.

**M6 — Out-of-process plugin scanning**
The `--scan-plugin` self-exec pattern from §2.1.
*Acceptance:* scanning a deliberately crash-inducing test plugin (a small
test double built for this purpose, not a real third-party plugin) kills
only the scanner process; the main app stays up and marks that plugin
unusable rather than unusable-and-also-the-app-just-died.

**M7 — CLAP hosting**
Resolve the §2.2 decision (alpha `juce_clap_hosting` module vs. a
hand-rolled `AudioPluginFormat` wrapper against `clap-headers`) before
starting. Extend plugin loading to also cover CLAP through the same
`AudioPluginFormatManager` path proven in M5.
*Acceptance:* a CLAP plugin loads and processes audio through the same
device-node path as VST3 — same macro strip, same Edit button behavior,
no format-specific special-casing visible in the UI.

**M8 — Persistence**
`ValueTree` save/load plus per-plugin state blobs, as specified in §7.
*Acceptance:* save a project with at least one native node and one loaded
plugin at a non-default parameter value, quit, relaunch, load — the
graph, connections, and plugin parameter values are identical to before
quitting.

**M9 — Out-of-process real-time isolation (optional hardening)**
The deferred design in §5.3.
*Acceptance:* forcibly killing the child process hosting one plugin node
(via a debug "simulate crash" command) leaves the rest of the graph
playing, visibly marks that node crashed, and a "restart plugin" action
successfully reloads it with its prior parameter state.

**M10 — Polish pass**
Sample-accurate automation lanes, MIDI editor, mixing console view,
remaining crash-recovery UX, and a performance pass under a large/wide
graph. Scope and acceptance criteria for each piece get defined when this
milestone starts — it isn't a single checkable gate like M0–M9.
