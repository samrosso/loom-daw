# Distortion node: design spec

Status: approved for implementation, 2026-11-14.
Owner decisions recorded here:

- A new `NodeKind::Distortion`. `Saturation` stays untouched so old projects load unchanged.
- The Custom drawn curve ships with the node, not later.
- Oversampling factor and filter type are user choices on the node. No CPU guard rails.

## 1. Goal

A multi-mode distortion that covers soft saturation through wavefolding and bitcrushing in one node.
It focuses on what cannot be patched from existing nodes: everything inside the nonlinear loop.
Filters around the shaper, a clean low band, envelope-driven drive, internal feedback and a drawn transfer curve.

Full multiband stays out of scope. BandSplitter plus several Distortion nodes already covers it.

## 2. Ports

Same bus rules as Compressor: main bus declared first, then the key bus.
See `CompressorProcessor.h`'s "sidechain bus" DESIGN NOTE.

| Id | Name | Kind | Dir | Channels |
|---|---|---|---|---|
| 1 | Audio In | Audio | In | 2 |
| 2 | Key In | Audio | In | 2 |
| 3 | Audio Out | Audio | Out | 2 |

Key In feeds the Dynamics and Gate detectors.
An unwired or all-zero Key In falls back to the main input, exactly like Compressor.
Control modulation reaches params through the usual `mappedControlPort` path, no extra ports.

## 3. Parameters

All continuous params are `ModulatableParam` with the usual ramp and modulation hooks.
Stepped params are never modulation targets, per `ParamDescriptor::stepped`.
Option labels live in `STEPPED_OPTION_LABELS["distortion"]` in `DeviceNode.tsx`, in enum order.

| Id | Name | Range | Default | Kind |
|---|---|---|---|---|
| 1 | Mode A | Soft, Hard, Tube, Fuzz, Fold, Sine Fold, Rectify, Crush, Custom | Soft | stepped |
| 2 | Mode B | same list | Fold | stepped |
| 3 | Morph | 0 to 1 | 0 | continuous |
| 4 | Drive | 0 to +48 dB | +12 dB | continuous, dB |
| 5 | Shape A | 0 to 1 | 0.5 | continuous |
| 6 | Shape B | 0 to 1 | 0.5 | continuous |
| 7 | Bias | -1 to 1 | 0 | continuous |
| 8 | Input Gain | -24 to +24 dB | 0 dB | continuous, dB |
| 9 | Output Gain | -24 to +12 dB | 0 dB | continuous, dB |
| 10 | Mix | 0 to 1 | 1 | continuous |
| 11 | Auto Gain | off, on | on | checkbox |
| 12 | Tone | 1 kHz to 20 kHz | 20 kHz | continuous, Hz |
| 13 | Emphasis | -12 to +12 dB | 0 dB | continuous, dB |
| 14 | Emphasis Freq | 200 Hz to 5 kHz | 1 kHz | continuous, Hz |
| 15 | Low Keep | 20 Hz to 500 Hz | 20 Hz | continuous, Hz |
| 16 | Stereo Mode | L/R, M/S | L/R | stepped |
| 17 | Spread | 0 to 1 | 0 | continuous |
| 18 | Dynamics | -1 to 1 | 0 | continuous |
| 19 | Response | 1 to 200 ms | 20 ms | continuous |
| 20 | Sag | 0 to 1 | 0 | continuous |
| 21 | Gate | -90 to -20 dB | -90 dB | continuous, dB |
| 22 | Feedback | 0 to 0.95 | 0 | continuous |
| 23 | Feedback Tone | 200 Hz to 12 kHz | 3 kHz | continuous, Hz |
| 24 | Crush Rate | 200 Hz to 48 kHz | 48 kHz | continuous, Hz |
| 25 | Oversampling | Off, 2x, 4x, 8x, 16x | 4x | stepped |
| 26 | OS Filter | IIR, FIR | IIR | stepped |

"Off" positions sit at range ends: Tone 20 kHz, Low Keep 20 Hz, Gate -90 dB, Crush Rate 48 kHz.
At those values the stage must be bypassed in code, not merely inaudible.
Crush Rate is bypassed whenever it reaches the graph sample rate or above.

Make sure `isLogarithmicParamName` picks up the Hz and dB params.
Check Drive, Emphasis and Response by hand, since the heuristic is name-based.

## 4. Signal flow

Per block, per channel. "Base rate" is the graph rate; "OS rate" is base rate times the factor.

```
Audio In
  -> Input Gain
  -> Low Keep crossover (LR4, base rate) ----------- low band ---------+
  -> high band:                                                        |
       -> M/S encode, if Stereo Mode = M/S                             |
       -> Emphasis tilt, pre                                           |
       -> upsample                                                     |
       -> [ x + feedback ] -> Drive * Spread * Dynamics * Sag          |
       -> Shaper: (1 - Morph) * fA(x) + Morph * fB(x), Bias inside     |
       -> feedback tap: one-pole LP at Feedback Tone -> * Feedback     |
       -> downsample                                                   |
       -> Emphasis tilt, inverse                                       |
       -> DC blocker, always on                                        |
       -> Tone LP                                                      |
       -> Crush Rate sample-and-hold                                   |
       -> Gate gain                                                    |
       -> M/S decode                                                   |
  -> + low band, delayed by the OS latency <---------------------------+
  -> Auto Gain
  -> Mix against dry input, delayed by the OS latency
  -> Output Gain
Audio Out
```

Detectors for Dynamics, Sag and Gate run at base rate.
Their per-sample values are held across OS sub-samples.
This mirrors how `SaturationProcessor` advances smoothers once per input sample.

### 4.1 Shaper modes

Each mode is a pure function `f(x, shape)` bounded to [-1, 1].
`x = drive * (in + bias)`. Bias DC is removed as `f(x) - f(drive * bias)`.
The formulas below are reference shapes; exact curves may be tuned during implementation.
The hard requirements: bounded output, no NaN for any finite input, deterministic, allocation-free.

| Mode | Character | Shape controls |
|---|---|---|
| Soft | `x / (1 + abs(x)^k)^(1/k)`, k = 1 + 7 * shape | knee, from round to near-hard |
| Hard | clip to ±1 | knee width, 0 is a pure hard clip |
| Tube | asymmetric: negative half clips earlier and softer | asymmetry amount, even harmonics |
| Fuzz | partial half-wave rectify, then a steep soft clip | rectify amount; pair with Gate |
| Fold | triangle wavefolder | rounding of the fold peaks |
| Sine Fold | blend tanh(x) to sin(π/2 · x) | blend amount |
| Rectify | half-wave to full-wave blend, then soft clip | 0 half, 1 full |
| Crush | quantize to 16 - 15 * shape bits | bit depth |
| Custom | the drawn curve, see section 5 | unused, knob greyed |

Morph crossfades the two shaper outputs, not their inputs.
Cost is two shaper evaluations per OS sample. Skip fB when Morph is exactly 0, skip fA at exactly 1.

A Mode A or Mode B change crossfades old and new function outputs over 20 ms.
Stepped params jump; this crossfade is what keeps a mode switch click-free.

### 4.2 Dynamics, Sag, Gate

- **Dynamics:** an envelope follower on the detector signal, time constant Response.
  Positive values add drive on loud input, up to +24 dB at 1. Negative values remove drive, so hits clean up.
- **Sag:** an envelope of the shaper output power. It lowers drive and nudges bias on loud passages, like a sagging supply.
  Its time constant is fixed and slow, about 80 ms attack and 300 ms release.
- **Gate:** detector against the Gate threshold. Attack 1 ms, hold 20 ms, release 80 ms.
  Applied to the wet signal after the shaper so feedback tails get cut too.

### 4.3 Feedback

One OS sample of delay, through a one-pole LP at Feedback Tone.
Coefficients are computed for the OS rate.
The loop is stable because every shaper is bounded and Feedback stays below 1.
Known behaviour: the feedback colour shifts with the oversampling factor. Document it, do not compensate.
This loop lives inside the processor, so `GraphModel::connect`'s cycle check is not involved.

### 4.4 Auto Gain

Compares input RMS, after Input Gain, with wet RMS before Mix.
About 300 ms window, matching `LevelTapProcessor`'s RMS smoothing.
Correction is clamped to ±24 dB and smoothed.
It freezes when input RMS falls under -70 dBFS, so silence does not pump the gain.

### 4.5 Stereo

M/S encodes before Emphasis and decodes after the Gate.
Spread scales drive by `1 + spread/2` on channel 0 and `1 - spread/2` on channel 1, in whichever domain is active.

## 5. Custom curve

### 5.1 Data

Reuses `CurveLfoPoint` and the descriptor's `curvePoints` field.
Persists through `saveCurvePoints` and `loadCurvePoints` with `VT::CurvePoint`, like CurveLfo.

Domain mapping: point x in [0, 1] stands for shaper input -1 to +1. Point y is the output, in [-1, 1].
Segments bend with `automationTensionShape`, the same math as CurveLfo.

The curve does not wrap. There is no closing segment.
Evaluation follows `evaluateOneShotCurve`'s rule: past the last point the value holds.
Inputs beyond ±1 hold the end values, so the curve hard-clips at its own endpoints.

Default curve, a gentle saturation S:
`{0, -1, -0.5}, {0.5, 0, 0.5}, {1, 1, 0}`.
The last point's tension is unused.

### 5.2 Hand-off to the audio thread

Same as `CurveLfoProcessor::setCurve`:

- Message thread only.
- Rasterize into a 4096-entry table over [-1, 1].
- Publish through the 3-slot round-robin buffer with an atomic index.
- The audio thread does linear interpolation with endpoint clamping. No wrap mask, unlike CurveLfo.

### 5.3 Bridge

New native function `setDistortionCurve(nodeId, points) -> bool`.
`ProjectController` validates kind and point count, 2 to `CurveLfoProcessor::maxPoints`.
Points must be sorted by x, first at x = 0, last at x = 1, y clamped to [-1, 1].
One undo transaction per call, like `setCurveLfoPoints`.
Add the row to architecture.md's bridge table.

### 5.4 Editor

`DistortionCurveEditor.tsx`, opened from the node's Edit button into `EditorPanel.tsx`'s bottom panel.
The Edit button shows whenever Mode A or Mode B is Custom.

Build it on a shared curve canvas extracted from `CurveLfoEditor.tsx` and `OscillatorWaveformEditor.tsx`.
This is the third consumer, so the fork stops here.
If extraction turns out risky, fork once more and record why in the file header.

Differences from the CurveLfo editor:

- X axis reads input -1 to +1. A faint identity diagonal is drawn as a guide.
- Both the first and the last points are pinned in x.
- A **Mirror** toggle makes edits odd-symmetric: moving a point at x also moves its twin at 1 - x with y negated.
  Editor-only state, on by default, not persisted.
- A live dot shows the current input peak on the curve, from the push in section 7.
- **Copy Mode A** samples Mode A's current shape into 17 points. Handy for starting a custom curve from a known one.

Commits on pointerup, one undo step per gesture, same as the existing editors.

## 6. Oversampling and latency

### 6.1 Engines

`prepareToPlay` builds all eight `juce::dsp::Oversampling` engines: 2x, 4x, 8x, 16x, each in IIR and FIR.
- IIR: `filterHalfBandPolyphaseIIR`, as in Saturation.
- FIR: `filterHalfBandFIREquiripple` with `setUsingIntegerLatency(true)`.

`processBlock` picks the engine through a relaxed atomic index. Switching never allocates.
Memory stays small: about 64 KB per 16x engine at 512-sample stereo blocks.

On a factor or filter change: a 2 ms fade out, reset the new engine, a 2 ms fade in.
The click-free swap is the fade, not a crossfade between engines.

### 6.2 Reported latency

- IIR: report 0, same as Saturation. Its phase delay is tiny and non-integer.
- FIR: report the engine's integer latency through `setLatencySamples`.

Latency changes must rebuild the graph so compensation follows.
Generalize `GraphModel::syncLimiterLatency` into `syncNodeLatency(id)`, driven by a new optional `NodeKindTraits` hook.
Limiter becomes its first user, Distortion the second.
`setParam` on Oversampling or OS Filter triggers it.

### 6.3 Dry and low paths

The dry signal for Mix and the Low Keep low band both skip the oversampler.
Both go through one fixed delay line sized for the largest FIR latency, set to the current reported latency.
With IIR the delay is 0. A partial Mix then shows a slight phase colour. Accepted and documented.

## 7. Live state

A `pollState` trait pushes, at the 30 Hz tick:

- input peak and output peak;
- Auto Gain correction in dB;
- reported latency in samples;
- the effective transfer curve as 128 points, only when it changed.

The processor publishes its post-modulation Drive, Bias, Shape A, Shape B and Morph as relaxed atomics once per block.
The message thread rasterizes the 128 points from those plus the current Custom table.
The frontend never re-implements shaper math. The backend stays the single source of truth.

The curve shows the static shaper only: Bias, Drive, Morph, Shapes. Filters, Dynamics and Sag are left out.

## 8. Node UI

`DistortionNode.tsx`, a dedicated renderer. DeviceNode is not enough for the curve display.

Layout, top to bottom:

1. **Header row:** Mode A select, Morph knob, Mode B select.
2. **Transfer display:** the pushed curve, an identity diagonal, the input peak dot, in and out meters on the sides.
3. **Main knobs:** Drive, Shape A, Shape B, Bias, Mix, Output Gain, Auto Gain checkbox.
4. **Collapsible sections:**
   - Tone: Emphasis, Emphasis Freq, Tone, Low Keep.
   - Dynamics: Dynamics, Response, Sag, Gate.
   - Feedback: Feedback, Feedback Tone.
   - Crush: Crush Rate.
   - Stereo: Stereo Mode, Spread.
   - Quality: Oversampling, OS Filter, latency readout in ms.
5. **Edit button** for the Custom curve, see 5.4.

Visual rules:

- Violet stays reserved for modulation. Selected chips use the green "selected" style.
- Shape knobs grey out when their mode is Custom.
- Input Gain sits in the Tone section header, so the main row stays short.
- Use existing primitives: `lib/knob/Knob.tsx`, `Checkbox`, `Select`.

## 9. Registration checklist

- `NodeKind::Distortion` in `GraphTypes.h`, appended at the end of the enum.
- `DistortionTraits.cpp` with descriptor, restore, poll, save, load and bridge hooks. Register it in `NodeKindRegistry.cpp`.
- `DistortionProcessor.h/.cpp` in `Source/Nodes/`.
- `ui/src/types.ts` kept in sync by hand, gotcha 8.
- Palette entry under effects, label "Distortion".
- `CMakeLists.txt` sources, including the tests.
- architecture.md: node table row, processor table row, bridge row.
- status.md: one milestone row when it lands.

## 10. Real-time rules

Everything in `processBlock` follows conventions.md:
no allocation, no lock, no throw, no syscall.
All engines, delay lines, tables and detector state are allocated in `prepareToPlay` or the constructor.
Curve updates go through the triple buffer only.

## 11. Tests

Unit tests in `DistortionProcessorTests.cpp`:

1. Descriptor: port ids and order, every param id, range and default.
2. Mix = 0 with IIR: output equals input exactly.
3. Mix = 0 with FIR at each factor: output equals input delayed by the reported latency.
4. Every mode at ±10 input and Drive +48 dB: output bounded, no NaN, no Inf.
5. With Bias = 0.8: output DC under -60 dBFS after one second.
6. Morph = 0 matches pure Mode A; Morph = 1 matches pure Mode B.
7. Custom identity curve, Drive 0 dB, Off oversampling: output matches input within table error.
8. Custom curve beyond ±1 input holds the endpoint values.
9. Mode switch: no sample-to-sample jump above a set threshold during the 20 ms crossfade.
10. Oversampling switch while running: no allocation, no NaN, no jump above threshold.
11. Latency: each factor and filter combo reports the expected value, and the graph total updates after `setParam`.
12. Aliasing: a 7 kHz sine at high Drive in Hard mode shows less non-harmonic energy at 16x than at Off.
13. Key In unwired: Dynamics follows the main input. Wired: it follows Key In.
14. Feedback at 0.95 in every mode stays bounded over 10 seconds of noise.
15. Persistence: params and curve points survive save and load. A project without Distortion loads unchanged.

Bench: add Distortion to `NodeBenchTests.cpp` at Off, 4x IIR and 16x FIR.
The numbers go into the commit message, no threshold.

## 12. Delivery order

The spec covers the whole node. Implementation lands in this order, each step committed on its own:

1. Processor core: modes, Morph, Drive, Bias, Mix, Output, DC blocker, Auto Gain. DeviceNode as temporary UI.
2. Oversampling engines, FIR latency, `syncNodeLatency` generalization.
3. Tone stage: Emphasis, Tone, Low Keep, Stereo, Spread.
4. Dynamics, Sag, Gate, Key In, Feedback, Crush Rate.
5. Custom curve: data, persistence, bridge, shared canvas extraction, editor.
6. `DistortionNode.tsx`, live push, transfer display.

## 13. Out of scope

- In-node multiband. Use BandSplitter.
- Circuit modelling: tape hysteresis, wave digital filters.
- Crossfading between oversampling engines. The 2 ms fade is enough.
- Converting Saturation nodes into Distortion nodes.

## 14. Open points

To settle during implementation, without blocking the start:

- Exact Tube and Fuzz formulas, tuned by ear against the bounds in 4.1.
- Whether Drive should share Saturation's linear range for muscle memory. This spec picks dB.
- Mode B default: Fold is a guess. Any mode works.
