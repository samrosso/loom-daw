# Drum Kit and Drum Pattern nodes: design spec

Status: draft for review, 2026-11-25.
Owner decisions recorded here:

- Patterns live in a new `NodeKind::DrumPattern`. `Sequencer` stays untouched.
- The Drum Kit has 16 fixed pads. No banks.
- No effects inside a pad. Filters, saturation and the rest go through the graph, via pad ports.
- Drum Pattern lanes show the pad names of a Drum Kit wired directly to its MIDI Out.
- Palette names: "Drum Kit" and "Drum Pattern".

Everything else below is a proposal. Section 13 lists the calls that still need a yes.

## 1. Goal

A drum instrument that fits Loom's graph model.
One node plays 16 samples from MIDI, mixes them to one stereo out, and can expose any pad on its own port.
A second node writes multi-lane step patterns and sends plain MIDI.

The two nodes are independent. The Drum Kit plays from a Piano Roll, a controller or a plugin.
The Drum Pattern drives any MIDI instrument, including a hosted drum plugin.

## 2. Drum Kit: pads and notes

- Pad `i`, 0 to 15, answers MIDI note `36 + i`. Pad 0 is C1 in Loom's naming, where 60 is C3.
- Notes outside 36 to 51 are ignored. MIDI channel is ignored.
- The grid shows pad 0 bottom left, pad 3 bottom right, pad 15 top right. Same layout as common pad controllers.
- 36 to 51 covers the General MIDI kit core: Kick 36, Snare 38, closed hat 42, open hat 46, crash 49, ride 51.
- A new node starts with 16 empty pads. Loom ships no samples.
- A pad's name defaults to its file name without extension. The user can rename it. An empty pad shows "Pad N".

## 3. Drum Kit: ports

| Id | Name | Kind | Dir | Channels |
|---|---|---|---|---|
| 1 | MIDI In | Midi | In | 0 |
| 2 | Audio Out | Audio | Out | 2 |
| 100 + i | `<pad name> Out` | Audio | Out | 2 |

- Port `100 + i` exists only while pad `i` has Output set to Port. Its name follows the pad name.
- A pad on Port leaves the main mix. Audio Out never carries it.
- Control In ports are minted on demand by `GraphModel::setControlTarget`, as for every node.

### 3.1 Channel ranges

Pad ports come and go in any order, so cumulative channel summing would misroute surviving edges.
Use the AudioSwitch rule instead: a channel range derived from the port id.
Add a `NodeKind::DrumKit` case to `audioChannelRangeForPort` in `GraphModel.cpp`:

- Audio Out: `{ 0, 2 }`.
- Pad port `100 + i`: `{ 2 + 2i, 2 }`.

The processor always declares a 34-channel output bus, the "wide fixed live bus" trick Mixer and Passthrough use.
Unexposed pad channels stay zeroed. The cost is buffer width, not DSP.

### 3.2 Port changes

Switching a pad to Port adds its port. Switching back removes it and unwires its edges.
Both go through `GraphModel::setNodePorts`, as one undo step with the Output change.
Renaming a pad renames its port in the same transaction.

## 4. Drum Kit: parameters

Every pad has the same 13 params. Ids are blocked per pad so a pad can gain params later without renumbering:

`paramId(pad, local) = 1000 + pad * 32 + local`

| Local | Name | Range | Default | Kind |
|---|---|---|---|---|
| 1 | Gain | -60 to +6 dB | 0 dB | continuous, dB, `SamplerProcessor::gainRange` |
| 2 | Pan | -1 to 1 | 0 | continuous |
| 3 | Tune | -24 to +24 st | 0 | continuous |
| 4 | Start | 0 to 1 | 0 | continuous, read at note-on |
| 5 | End | 0 to 1 | 1 | continuous, read at note-on |
| 6 | Attack | 0 to 200 ms | 0 ms | continuous, read at note-on |
| 7 | Decay | 5 ms to 5000 ms | 5000 ms, shown as Off | continuous, read at note-on |
| 8 | Release | 1 to 2000 ms | 50 ms | continuous, Gate mode only |
| 9 | Velocity | 0 to 1 | 1 | continuous, velocity to gain amount |
| 10 | Mode | Trigger, Gate | Trigger | stepped |
| 11 | Reverse | off, on | off | stepped, dedicated path |
| 12 | Choke | Off, 1, 2, 3, 4 | Off | stepped |
| 13 | Output | Mix, Port | Mix | stepped, dedicated path |

- Param names follow the pad: "Snare Tune". Renaming a pad renames its 13 params in the same transaction.
  Automation, MIDI mappings and control targets key on param id, so a rename never breaks them. A test covers it.
- Every pad param has `exposed = false`, like Mixer's Mute and Rec. DeviceNode would otherwise list 208 knobs.
  Check that `exposed = false` does not block MIDI Learn, modulation or automation. If it does, add a separate flag.
- Gain, Pan and Tune are `ModulatableParam`, smoothed per sample, as in the Sampler.
- Start, End, Attack, Decay, Release and Velocity are plain atomics read at note-on. This is the Sampler's Start and End precedent.
- Decay at its maximum means Off: the voice plays to End with no decay.
- Reverse and Output are only written through their own `ProjectController` calls, never the generic `setParam` path.
  This is the Sequencer Rate precedent. Reverse swaps buffers and Output changes ports.

## 5. Drum Kit: engine

`DrumKitProcessor`, one `juce::AudioProcessor`, MIDI in, 34 channels out.

### 5.1 Samples

- One triple-buffered slot set per pad, the same hand-off as `SamplerProcessor::setSample`.
  `setPadSample(pad, buffer, sourceRate)` is message-thread only.
- Reverse is resolved at the sample cache, like `AudioLoopClipDescriptor::reversed`.
  `ProjectController` hands the pad either the forward or the reversed decoded buffer.
  Start and End are measured on whichever buffer plays.
- Decoding goes through the cache `resolveAudioLoopSample` uses. A file used on several pads or nodes decodes once.

### 5.2 Voices

- A fixed pool of 32 voices, allocated in the constructor.
- A voice latches its pad, output channels, mode, Start, End, envelope times and velocity gain at note-on.
- Playback rate: `sourceRate / sampleRate * 2^(tune / 12)`, linear interpolation as in the Sampler. No keytracking.
- Retriggering a pad cuts that pad's sounding voice through the Sampler's steal tail, `stealFadeSeconds`.
- Pool full: steal the oldest voice, same tail.
- Velocity gain: `lerp(1, velocity, Velocity param)`, velocity normalized to 0..1.

### 5.3 Envelope

- Attack: linear 0 to 1 over Attack ms.
- Decay: from 1 to silence over Decay ms, using the Sampler's `exponentialFall` curve. Skipped when Decay is Off.
- End declick over `endDeclickSeconds`, as in the Sampler.
- Trigger mode ignores note-off. Gate mode starts Release on note-off.
- CC64 is ignored. All Notes Off releases Gate voices. All Sound Off kills every voice through the steal tail.

### 5.4 Choke

A note-on on a pad with Choke group `g > 0` fades every other sounding voice whose pad is in group `g`.
The fade is 5 ms and starts at the note-on's sample offset, not at block start.
The scan is over the 32-voice pool. No allocation.

### 5.5 Audition from the UI

Clicking a pad plays it through the real node, so the user hears its effects chain.
The message thread pushes note-on and note-off into a `juce::AbstractFifo`, the `PianoInputProcessor` precedent.
`processBlock` drains it into the block's MIDI at offset 0.
Audition needs a running audio device but not a playing transport.

## 6. Drum Kit: data and persistence

New descriptor field:

```cpp
struct DrumPadDescriptor
{
    juce::String samplePath;   // sole persisted truth, samplePath's precedent
    juce::String name;         // empty = derive from file name
};
std::array<DrumPadDescriptor, 16> drumPads;
```

- Saved as `<DrumPad index="i" path="..." name="..."/>` children. Missing children load as empty pads.
- `reloadLiveDrumKitNodes()` re-resolves every pad on undo, redo and project load, beside `reloadLiveSamplerNodes()`.
- A missing file keeps its path and shows a missing state on the pad, same as the Sampler.
- `holdsSample` stays false. That flag means the single `samplePath` field.
- Bridge state: `drumPads: [{ index, name, fileName, path, missing }]`.
- Hand-sync `types.ts`, gotcha 8.

## 7. Drum Kit: bridge

All are one undo step and return a `NodePatch`, or `false` on refusal.

| Function | Args | Notes |
|---|---|---|
| `loadDrumPadSample` | nodeId, pad, path | Also the drop target for the Samples browser. |
| `loadDrumPadSamples` | nodeId, pad, paths | First file goes to `pad`. Others fill the next empty pads upward. No wrap. Extra files are skipped and counted in the result. |
| `chooseDrumPadSample` | nodeId, pad | File chooser, `loadSample` precedent. |
| `clearDrumPad` | nodeId, pad | Clears path and name. Keeps params. Removes its port if on Port. |
| `renameDrumPad` | nodeId, pad, name | Renames pad, params and port together. |
| `setDrumPadReverse` | nodeId, pad, on | Swaps the live buffer. |
| `setDrumPadOutput` | nodeId, pad, port | Adds or removes the pad port. |
| `auditionDrumPad` | nodeId, pad, velocity, on | No undo step. Not part of the project. |

Add each row to architecture.md's bridge table.

## 8. Drum Kit: live state and UI

### 8.1 Live state

`pollState` pushes a `drum-kit-update` event at the 30 Hz tick:

- per pad, a trigger counter and the last velocity, so the UI flashes each hit even when two land in one tick;
- per pad, the newest voice's playback fraction, or -1, for the selected pad's waveform playhead.

The processor writes both as relaxed atomics, the `getCurrentPlaybackFraction` contract.

### 8.2 `DrumKitNode.tsx`

Top to bottom:

1. Header: title.
2. Ports.
3. Pad grid, 4 by 4. Each pad shows name, note name and a choke badge like "G1". A cyan dot marks a pad on Port.
4. Selected pad editor:
   - waveform through `lib/waveform.ts`, with Start and End markers, draggable;
   - knobs: Gain, Pan, Tune, Velocity, Attack, Decay, and Release when Mode is Gate;
   - chips: Mode, Reverse, Choke, Output.

Behaviour:

- Click a pad: select it and audition at velocity 100. Keyboard Enter and Space do the same.
- Drop a file from the Samples browser on a pad: `loadDrumPadSample`. Several files: `loadDrumPadSamples`.
- Hover preview in the browser stays `SamplePreviewPlayer`, unchanged.
- Right-click a pad: Load, Rename, Clear.
- The selected pad is UI state. Not persisted, not undoable.

Visual rules:

- Selected pad and selected chips use the green "selected" style. Violet stays reserved for modulation.
- Empty pads use a dashed border, like `.waveform-placeholder`.
- A hit flashes the pad in cyan, the audio port colour, scaled by velocity.
- Use existing primitives: `lib/knob/Knob.tsx`, chip buttons, `Select`.

## 9. Drum Pattern

### 9.1 Ports

| Id | Name | Kind | Dir |
|---|---|---|---|
| 1 | MIDI Out | Midi | Out |
| 2 | Trigger | Midi | In |

Trigger behaves exactly like the Sequencer's: a note-on restarts the pattern at its sample offset. Ignored while the transport is stopped.

### 9.2 Lanes and data

- Always 16 lanes, notes 36 to 51, one per Drum Kit pad. No lane list to persist.
- Hits reuse `midiNotes` and `patternLengthBeats`. One hit is one `MidiNoteDescriptor`:
  `pitch` = lane note, `startBeat` = step index times step length, `lengthBeats` = one step, `velocity`.
- Length: 1 to 64 steps, the Sequencer's `MAX_STEPS`. Default 16 steps of a sixteenth.
- Validation at the `ProjectController` boundary: pitch in 36 to 51, start on the step grid, at most one hit per lane and step.

### 9.3 Parameters

| Id | Name | Range | Default | Kind |
|---|---|---|---|---|
| 1 | Rate | Sequencer's division table | 1/16 | stepped, only via `setDrumPatternRate` |
| 2 | Swing | 0 to 1 | 0 | continuous, modulatable |
| 3 | One-Shot | off, on | off | stepped |

- Rate rescales the stored pattern in the same undo step, as `setSequencerRate` does.
- Swing uses the Arpeggiator's meaning: 1 delays every odd step by half a step.
  The delay applies to the note's start and end. A swung end never crosses the pattern length.
- One-Shot: the Sequencer's semantics, including the stale-anchor fix when it is switched back off.

### 9.4 Engine

`DrumPatternProcessor`, a pure MIDI generator.

- Multi-pitch playback follows `PianoRollProcessor`: chronological event sort, ownership steal with an off before each on.
- Trigger anchor and One-Shot follow `SequencerProcessor`, including the absolute-sample-position beat window.
- Pattern hand-off: the triple buffer both already use, with a fixed 1024-note snapshot. 16 lanes by 64 steps fits.
- Extracting a shared playback core from those two processors is allowed, not required.
  If it is not clean, copy and say so in a `DESIGN NOTE`.

### 9.5 Bridge and live state

| Function | Args | Notes |
|---|---|---|
| `setDrumPatternSteps` | nodeId, notes, patternLengthBeats | Replaces all hits. One undo step. `setSequencerSteps` shape. |
| `setDrumPatternRate` | nodeId, rateIndex | Rescales the pattern. One undo step. |

The playhead anchor is pushed like the Sequencer's.
Generalize `sequencerAnchorChanges` to cover both kinds rather than adding a twin vector.

### 9.6 `DrumPatternNode.tsx`

1. Header: title, Rate select, Length field.
2. Ports.
3. Grid: one row per lane, highest note on top. Beat boundaries every 4 steps. Amber playhead through the existing playhead overlay.
4. Footer: Swing knob, One-Shot chip.

Cells:

- Click toggles a hit at velocity 100.
- Shift-click toggles accent, velocity 127.
- Vertical drag on a lit cell sets velocity 1 to 127. Cell opacity shows velocity. Emerald, as the Sequencer's velocity.
- Commit on pointerup, one undo step per gesture.

Lane labels:

- If MIDI Out has a direct edge to a Drum Kit, each lane shows that pad's name. Several kits: lowest edge id wins.
- Otherwise lanes show the note name, "C1" to "D#2".
- The lookup is frontend only, from the store's edges and nodes. No backend coupling. Tunnels and groups are not followed.
- A "Compact" toggle hides lanes with no hits and no loaded pad. On by default when a kit is wired. UI state only.

## 10. Registration checklist

For each of `DrumKit` and `DrumPattern`:

- `NodeKind` in `GraphTypes.h`, appended at the end of the enum.
- `<Kind>Traits.cpp` with descriptor, restore, poll, save, load and bridge hooks. Register in `NodeKindRegistry.cpp`.
- `<Kind>Processor.h/.cpp` in `Source/Nodes/`.
- `KIND_FAMILY` in `lib/kindFamily.ts`: Drum Kit is `audio`, Drum Pattern is `midi`.
- `ui/src/types.ts` kept in sync by hand, gotcha 8.
- Palette entry: Drum Kit with instruments, Drum Pattern with MIDI sources.
- `PALETTE_KIND_PORTS` in `Canvas.tsx`.
- `CMakeLists.txt` sources, including tests.
- architecture.md: node table, processor sections, bridge rows, the `audioChannelRangeForPort` exception.
- status.md: one milestone row per landed step.

## 11. Real-time rules

Everything in both `processBlock`s follows conventions.md: no allocation, no lock, no throw, no syscall.

- Voice pool, pattern snapshot, event arrays and audition FIFO are sized in the constructor or `prepareToPlay`.
- Sample buffers only change through the per-pad triple buffer.
- Port changes happen on the message thread through `GraphModel`, never from the processor.

## 12. Tests

`DrumKitProcessorTests.cpp`:

1. Descriptor: port ids, every pad param id, range and default.
2. Note 36 + i plays pad i only. Notes 35 and 52 play nothing.
3. Pad on Mix writes channels 0 and 1 only. Pad on Port writes `2 + 2i` and `3 + 2i` only.
4. Choke: a group-1 note-on silences other group-1 voices within 5 ms of its own offset. Other groups ring on.
5. Retrigger of the same pad: no sample-to-sample jump above a set threshold.
6. Pool exhaustion with 40 rapid hits: no NaN, no click above threshold, 32 voices at most.
7. Trigger mode ignores note-off. Gate mode releases on it.
8. Decay Off plays to End. Decay 50 ms is silent 60 ms after onset.
9. Velocity param 0 makes velocity 1 and 127 equal in level.
10. Reverse: output equals the forward sample reversed, at Tune 0.
11. Audition FIFO: a pushed note sounds within one block with the transport stopped.

`ProjectControllerTests.cpp`:

12. `setDrumPadOutput` adds port `100 + i`. Back to Mix removes it and its edges. Undo restores both.
13. Exposing pads 3 then 1, then hiding 3: the edge on pad 1's port keeps its channels.
14. `renameDrumPad` renames pad, params and port. Automation and a MIDI mapping on that pad still work.
15. `loadDrumPadSamples` with 5 files from pad 14: pads 14 and 15 filled, 3 reported skipped.
16. Persistence: paths, names, params and exposed ports survive save and load. Missing file shows missing.
17. Freeze a subgraph fed by a pad port: the frozen render matches the live render.

`DrumPatternProcessorTests.cpp`:

18. Hits on several lanes in one step fire in one block, correct pitches and velocities.
19. Swing 1: odd steps start half a step late. The last step's end stays inside the pattern.
20. Trigger and One-Shot: the Sequencer's existing cases, ported.
21. `setDrumPatternRate` rescales hits. Undo restores them.
22. Validation refuses pitch 35, an off-grid start and duplicate hits.

Bench: add Drum Kit to `NodeBenchTests.cpp` with 16 pads hit every sixteenth at 140 BPM. Numbers go in the commit message.

## 13. Open points

Proposals in this spec that still need a yes:

- 32 voices. Cheap, and drums rarely need more.
- Retriggering a pad cuts its previous voice. Some open-hat and cymbal styles prefer overlap. Could become a per-pad param later.
- Four choke groups.
- The 13 per-pad params, especially dropping Sustain and Loop from the Sampler model.
- The pad audition path goes through the real node, not `SamplePreviewPlayer`.
- Drum Pattern is fixed to 16 lanes on notes 36 to 51. A plugin kit mapped elsewhere needs a Piano Roll.

## 14. Delivery order

Each step is committed on its own, with tests:

1. `DrumKitProcessor` core: pads, voices, envelope, choke, Mix out. Minimal placeholder UI.
2. Persistence, sample cache, reload on undo and load, bridge load calls, Samples browser drop.
3. Pad ports: `audioChannelRangeForPort` case, `setDrumPadOutput`, rename.
4. `DrumKitNode.tsx` with pad grid, editor, live push, audition.
5. `DrumPatternProcessor`, bridge, persistence.
6. `DrumPatternNode.tsx` with grid, swing, lane names from the wired kit.

## 15. Out of scope

Decided out:

- Pad banks beyond 16.
- Effects inside a pad.

Later, each its own spec:

- Slicing a loop onto pads, with a matching Drum Pattern.
- Velocity layers and round robin.
- Swapping or moving pads by drag. Edges, automation and mappings would have to follow.
- Resampler "To Pad", beside "To Sampler".
- Kit presets. Check first whether node presets already carry `drumPads`.
- A Drum Pattern lane in the arrangement.
- Per-step probability, ratchet and flam. Per-lane swing.
- Pad mute and solo.
