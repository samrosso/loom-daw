/**
 * Drives a scripted sequence of real bridge calls (addNode, connectEdge,
 * setParam, duplicateNode, moveNode, undo, redo, disconnectEdge, removeNode)
 * and reports pass/fail for each step, alongside the resulting ValueTree XML
 * dump.
 *
 * This is how M2's acceptance criterion — "the visible graph matching a
 * debug dump of the underlying ValueTree" — gets checked without a human at
 * the keyboard: it exercises the exact same bridge functions a real drag/
 * connect/delete gesture would call (Canvas.tsx and store.ts), so a pass
 * here means the full JS -> native function -> ProjectController ->
 * GraphModel/ProjectState -> response -> store refresh -> React re-render
 * path actually works, not just that the individual pieces compile.
 *
 * Only active with ?selftest=1 (see MainComponent.cpp's LOOM_SELFTEST
 * handling and scripts/selftest.ps1) — literal mouse drag-and-drop and
 * keyboard-driven delete still rely on React Flow's own tested handling of
 * onDrop/deleteKeyCode, which this script doesn't re-simulate.
 */
import { useEffect, useState } from "react";
import * as bridge from "@/bridge";
import { useGraphStore } from "@/store";
import { liveStore, type MeterNodeLiveState } from "@/live/liveStore";
import { getMeterSession, hasMeterSession, loudnessAt, LOUDNESS_BUCKETS, retainMeterSession } from "@/nodes/meter/meterSession";
import { EMPTY_ARRANGEMENT, type Arrangement, type ArrangementClip } from "@/types";
import { NODE_COLOR_PALETTE as PALETTE } from "@/lib/nodeColor";
import { freezeTargets } from "@/lib/freezeLock";

interface StepResult {
  label: string;
  pass: boolean;
  detail: string;
}

async function runSelfTest(
  report: (r: StepResult) => void,
  refresh: () => Promise<void>
): Promise<string> {
  // Every count this script asserts is RELATIVE to whatever was already on
  // the canvas when it started: a brand new project ships a pre-wired
  // Mixer -> Output (see ProjectController's constructor), and the final
  // step's old hardcoded absolute counts went stale the moment that landed.
  const baseline = await bridge.getGraphState();
  const baselineNodes = baseline.nodes.length;
  const baselineEdges = baseline.edges.length;

  const gainId = (await bridge.addNode("gain", 100, 100, 0)).newNodeId;
  report({ label: "addNode(gain)", pass: gainId > 0, detail: `id=${gainId}` });
  await refresh();

  const panId = (await bridge.addNode("pan", 400, 100, 0)).newNodeId;
  report({ label: "addNode(pan)", pass: panId > 0, detail: `id=${panId}` });
  await refresh();

  const mixerId = (await bridge.addNode("mixer", 250, 300, 0)).newNodeId;
  report({ label: "addNode(mixer)", pass: mixerId > 0, detail: `id=${mixerId}` });
  await refresh();

  const badEdge = await bridge.connectEdge(gainId, 1, panId, 1); // In -> In
  report({
    label: "connectEdge rejects In->In",
    pass: badEdge === 0,
    detail: `returned ${badEdge}, expected 0`,
  });

  const edge1 = await bridge.connectEdge(gainId, 2, panId, 1); // gain.out -> pan.in
  report({ label: "connectEdge(gain -> pan)", pass: edge1 > 0, detail: `id=${edge1}` });

  const edge2 = await bridge.connectEdge(panId, 2, mixerId, 1); // pan.out -> mixer.in1
  report({ label: "connectEdge(pan -> mixer)", pass: edge2 > 0, detail: `id=${edge2}` });
  await refresh();

  // M3: Output joins the palette as a real AudioGraphIOProcessor. Wiring the
  // mixer into it proves the same addNode/connectEdge path that placed
  // Gain/Pan/Mixer also reaches the live audio engine, not just the metadata
  // layer — GraphModel::createProcessorForKind is what actually backs this.
  const outputId = (await bridge.addNode("output", 550, 300, 0)).newNodeId;
  report({ label: "addNode(output)", pass: outputId > 0, detail: `id=${outputId}` });

  const edge3 = await bridge.connectEdge(mixerId, 2, outputId, 1); // mixer.out -> device output
  report({ label: "connectEdge(mixer -> output)", pass: edge3 > 0, detail: `id=${edge3}` });
  await refresh();

  await bridge.setParam(gainId, 1, 0.5);
  const afterSetParam = await bridge.getGraphState();
  const gainAfter = afterSetParam.nodes.find((n) => n.id === gainId);
  report({
    label: "setParam(gain, Gain, 0.5)",
    pass: gainAfter?.params[0]?.value === 0.5,
    detail: `Gain param = ${gainAfter?.params[0]?.value}`,
  });

  // Classic node-editor UX pass: duplicateNode should clone the gain's
  // current (non-default) param value under a fresh id, offset from the
  // source — then clean it up immediately so it doesn't affect the node
  // counts the later steps assert, and so this transaction isn't what the
  // upcoming undo()/redo() pair ends up targeting.
  const gainCopyId = await bridge.duplicateNode(gainId, 24, 24);
  const afterDuplicate = await bridge.getGraphState();
  const gainCopy = afterDuplicate.nodes.find((n) => n.id === gainCopyId);
  report({
    label: "duplicateNode(gain) clones its param value under a new id",
    pass: gainCopyId > 0 && gainCopyId !== gainId && gainCopy?.params[0]?.value === 0.5,
    detail: `newId=${gainCopyId}, param=${gainCopy?.params[0]?.value}`,
  });
  await bridge.removeNode(gainCopyId);
  await refresh();

  // Modulation system: setControlTarget creates a Control input port for
  // Gain's own param, an LFO's Mod Out wires into it, and the edge's
  // amount round-trips through getGraphState() — then everything is torn
  // down immediately so it doesn't affect the node/edge counts the final
  // checks below assert, same "duplicate then clean up" pattern the
  // duplicateNode step above already uses.
  const lfoId = (await bridge.addNode("lfo", 100, 400, 0)).newNodeId;
  report({ label: "addNode(lfo)", pass: lfoId > 0, detail: `id=${lfoId}` });

  const controlTargetOk = await bridge.setControlTarget(gainId, 1, true);
  const afterControlTarget = await bridge.getGraphState();
  const gainAfterTarget = afterControlTarget.nodes.find((n) => n.id === gainId);
  const controlPort = gainAfterTarget?.ports.find((p) => p.kind === "control" && p.direction === "in");
  report({
    label: "setControlTarget creates a Control input port on Gain's param",
    pass:
      !!controlTargetOk &&
      controlPort !== undefined &&
      gainAfterTarget?.params[0]?.mappedControlPort === controlPort?.id,
    detail: `ok=${!!controlTargetOk}, port=${controlPort?.id}, mappedControlPort=${gainAfterTarget?.params[0]?.mappedControlPort}`,
  });

  const lfoOutPort = afterControlTarget.nodes.find((n) => n.id === lfoId)?.ports.find((p) => p.direction === "out");
  const modEdge =
    controlPort && lfoOutPort ? await bridge.connectEdge(lfoId, lfoOutPort.id, gainId, controlPort.id) : 0;
  report({ label: "connectEdge(lfo -> gain's Control port)", pass: modEdge > 0, detail: `id=${modEdge}` });

  await bridge.setEdgeAmount(modEdge, 0.5);
  const afterAmount = await bridge.getGraphState();
  const modEdgeAfter = afterAmount.edges.find((e) => e.id === modEdge);
  report({
    label: "setEdgeAmount persists the edge's depth",
    pass: modEdgeAfter?.amount === 0.5,
    detail: `amount=${modEdgeAfter?.amount}`,
  });

  await bridge.setControlTarget(gainId, 1, false);
  const afterUnmap = await bridge.getGraphState();
  const gainAfterUnmap = afterUnmap.nodes.find((n) => n.id === gainId);
  report({
    label: "setControlTarget(false) removes the Control port and the edge",
    pass:
      gainAfterUnmap?.params[0]?.mappedControlPort === undefined &&
      !afterUnmap.edges.some((e) => e.id === modEdge),
    detail: `mappedControlPort=${gainAfterUnmap?.params[0]?.mappedControlPort}, edge still present=${afterUnmap.edges.some((e) => e.id === modEdge)}`,
  });

  await bridge.removeNode(lfoId);
  await refresh();

  // 3-Band Splitter — verify it spawns with 1 audio in + 3 audio outs
  // (Low/Mid/High) + 6 params (2 crossover freqs, Slope, 3 per-band Gain
  // knobs — see Source/Nodes/BandSplitterProcessor.h), that a param
  // round-trips through setParam, and that its multi-output-bus wiring
  // (GraphModel::createProcessorForKind, the first node with more than one
  // audio OUTPUT bus) reaches the live graph via connectEdge — then torn
  // down immediately, same "duplicate then clean up" pattern the LFO/
  // modulation-target steps above already use.
  const splitterId = (await bridge.addNode("bandsplitter", 100, 450, 0)).newNodeId;
  const afterSplitterAdd = await bridge.getGraphState();
  const splitterDesc = afterSplitterAdd.nodes.find((n) => n.id === splitterId);
  const splitterAudioIn = splitterDesc?.ports.find((p) => p.direction === "in" && p.kind === "audio");
  const splitterOutputs = splitterDesc?.ports.filter((p) => p.direction === "out") ?? [];
  report({
    label: "addNode(bandsplitter) spawns 1 audio in + 3 audio outs + 6 params",
    pass:
      splitterId > 0 &&
      splitterAudioIn !== undefined &&
      splitterOutputs.length === 3 &&
      splitterDesc?.params.length === 6,
    detail: `id=${splitterId}, outs=${splitterOutputs.length}, params=${splitterDesc?.params.length}`,
  });

  const freqParam = splitterDesc?.params[0]; // Low/Mid Freq
  await bridge.setParam(splitterId, freqParam?.id ?? 0, 300);
  const afterSplitterParam = await bridge.getGraphState();
  const splitterAfterParam = afterSplitterParam.nodes.find((n) => n.id === splitterId)?.params[0];
  report({
    label: "setParam(bandsplitter, Low/Mid Freq, 300)",
    pass: splitterAfterParam?.value === 300,
    detail: `value=${splitterAfterParam?.value}`,
  });

  const splitterOutputNodeId = (await bridge.addNode("output", 400, 450, 0)).newNodeId;
  const splitterEdge =
    splitterOutputs[0] && splitterOutputNodeId > 0
      ? await bridge.connectEdge(splitterId, splitterOutputs[0].id, splitterOutputNodeId, 1)
      : 0;
  report({
    label: "connectEdge(bandsplitter Low Out -> output) reaches the live multi-output-bus graph",
    pass: splitterEdge > 0,
    detail: `id=${splitterEdge}`,
  });

  await bridge.removeNode(splitterId);
  await bridge.removeNode(splitterOutputNodeId);
  await refresh();

  // Parametric EQ — 1 audio in + 1 audio out, Output Gain + Auto Gain + 8
  // bands x 6 params (see Source/Nodes/ParametricEqProcessor.h), Freq and Q
  // carry a log taper, and a band's Freq round-trips through setParam.
  const eqId = (await bridge.addNode("parametricEq", 100, 450, 0)).newNodeId;
  const eqDesc = (await bridge.getGraphState()).nodes.find((n) => n.id === eqId);
  const eqBand3Freq = eqDesc?.params.find((p) => p.id === 100 + 2 * 10 + 2);
  const eqBand3Q = eqDesc?.params.find((p) => p.id === 100 + 2 * 10 + 4);
  report({
    label: "addNode(parametricEq) spawns 1 audio in + 1 audio out + 50 params, log Freq/Q",
    pass:
      eqId > 0 &&
      eqDesc?.ports.length === 2 &&
      eqDesc?.params.length === 50 &&
      eqBand3Freq?.logarithmic === true &&
      eqBand3Q?.logarithmic === true,
    detail: `id=${eqId}, ports=${eqDesc?.ports.length}, params=${eqDesc?.params.length}, freqLog=${eqBand3Freq?.logarithmic}, qLog=${eqBand3Q?.logarithmic}`,
  });

  await bridge.setParam(eqId, eqBand3Freq?.id ?? 0, 2500);
  const eqFreqAfter = (await bridge.getGraphState()).nodes
    .find((n) => n.id === eqId)
    ?.params.find((p) => p.id === eqBand3Freq?.id);
  report({
    label: "setParam(parametricEq, Band 3 Freq, 2500)",
    pass: eqFreqAfter?.value === 2500,
    detail: `value=${eqFreqAfter?.value}`,
  });

  await bridge.removeNode(eqId);
  await refresh();

  // Arpeggiator — 1 MIDI in + 1 MIDI out, Mode/Rate/Feel/Octaves/Gate/
  // Swing/Latch (see Source/Nodes/ArpeggiatorProcessor.h), Rate defaulting
  // to 1/16 (index 4), and Mode round-trips through setParam.
  const arpId = (await bridge.addNode("arpeggiator", 100, 450, 0)).newNodeId;
  const arpDesc = (await bridge.getGraphState()).nodes.find((n) => n.id === arpId);
  const arpRate = arpDesc?.params.find((p) => p.id === 2);
  report({
    label: "addNode(arpeggiator) spawns 1 midi in + 1 midi out + 7 params, Rate 1/16",
    pass:
      arpId > 0 &&
      arpDesc?.ports.length === 2 &&
      arpDesc?.ports.every((p) => p.kind === "midi") === true &&
      arpDesc?.params.length === 7 &&
      arpRate?.value === 4,
    detail: `id=${arpId}, ports=${arpDesc?.ports.length}, params=${arpDesc?.params.length}, rate=${arpRate?.value}`,
  });

  await bridge.setParam(arpId, 1, 6);
  const arpModeAfter = (await bridge.getGraphState()).nodes.find((n) => n.id === arpId)?.params.find((p) => p.id === 1);
  report({
    label: "setParam(arpeggiator, Mode, Chord)",
    pass: arpModeAfter?.value === 6,
    detail: `value=${arpModeAfter?.value}`,
  });

  await bridge.removeNode(arpId);
  await refresh();

  // Pitch Tracker: 1 audio in + 1 MIDI out, no audio out, 5 params (see
  // Source/Nodes/PitchTrackerProcessor.h), Range Low defaulting to 36, and
  // Range High round-trips through setParam.
  const ptId = (await bridge.addNode("pitchTracker", 100, 450, 0)).newNodeId;
  const ptDesc = (await bridge.getGraphState()).nodes.find((n) => n.id === ptId);
  report({
    label: "addNode(pitchTracker) spawns 1 audio in + 1 midi out + 5 params, Range Low 36",
    pass:
      ptId > 0 &&
      ptDesc?.ports.length === 2 &&
      ptDesc?.ports.some((p) => p.kind === "audio" && p.direction === "in") === true &&
      ptDesc?.ports.some((p) => p.kind === "midi" && p.direction === "out") === true &&
      ptDesc?.params.length === 5 &&
      ptDesc?.params.find((p) => p.id === 1)?.value === 36,
    detail: `id=${ptId}, ports=${ptDesc?.ports.length}, params=${ptDesc?.params.length}`,
  });

  await bridge.setParam(ptId, 2, 72);
  const ptHighAfter = (await bridge.getGraphState()).nodes.find((n) => n.id === ptId)?.params.find((p) => p.id === 2);
  report({
    label: "setParam(pitchTracker, Range High, 72)",
    pass: ptHighAfter?.value === 72,
    detail: `value=${ptHighAfter?.value}`,
  });

  await bridge.removeNode(ptId);
  await refresh();

  // Tunnel In/Out: a new Out joins the newest In's channel, a retype on the
  // In carries the Out along, and a rename moves both ends. See
  // ProjectController::setTunnelKind/renameTunnelChannel.
  const tinId = (await bridge.addNode("tunnelIn", 100, 450, 0)).newNodeId;
  const toutId = (await bridge.addNode("tunnelOut", 300, 450, 0)).newNodeId;
  const tunnelPair = async () => {
    const nodes = (await bridge.getGraphState()).nodes;
    return { tin: nodes.find((n) => n.id === tinId), tout: nodes.find((n) => n.id === toutId) };
  };
  const fresh = await tunnelPair();
  report({
    label: "addNode(tunnelIn/tunnelOut) share a channel, Audio ports",
    pass:
      (fresh.tin?.tunnelChannel ?? "") !== "" &&
      fresh.tin?.tunnelChannel === fresh.tout?.tunnelChannel &&
      fresh.tin?.ports[0]?.kind === "audio" &&
      fresh.tout?.ports[0]?.direction === "out",
    detail: `in=${fresh.tin?.tunnelChannel}, out=${fresh.tout?.tunnelChannel}`,
  });

  const retyped = await bridge.setTunnelKind(tinId, "midi");
  const renamed = await bridge.renameTunnelChannel(tinId, "Selftest Tunnel");
  const edited = await tunnelPair();
  report({
    label: "setTunnelKind + renameTunnelChannel carry the Tunnel Out along",
    pass:
      retyped &&
      renamed &&
      edited.tout?.ports[0]?.kind === "midi" &&
      edited.tout?.tunnelChannel === "Selftest Tunnel",
    detail: `kind=${edited.tout?.ports[0]?.kind}, channel=${edited.tout?.tunnelChannel}`,
  });

  await bridge.removeNode(toutId);
  await bridge.removeNode(tinId);
  await refresh();

  // Granular — MIDI In + Audio In + Audio Out, 16 params (see Source/Nodes/
  // GranularProcessor.h), no sample yet, and Source round-trips to Live.
  const granularId = (await bridge.addNode("granular", 100, 450, 0)).newNodeId;
  const granularDesc = (await bridge.getGraphState()).nodes.find((n) => n.id === granularId);
  const granularKinds = granularDesc?.ports.map((p) => `${p.kind}:${p.direction}`).join(",");
  report({
    label: "addNode(granular) spawns midi in + audio in + audio out + 16 params, no sample",
    pass:
      granularId > 0 &&
      granularKinds === "midi:in,audio:in,audio:out" &&
      granularDesc?.params.length === 16 &&
      !granularDesc?.sampleFileName,
    detail: `id=${granularId}, ports=${granularKinds}, params=${granularDesc?.params.length}`,
  });

  await bridge.setParam(granularId, 2, 1);
  const granularSourceAfter = (await bridge.getGraphState()).nodes
    .find((n) => n.id === granularId)
    ?.params.find((p) => p.id === 2);
  report({
    label: "setParam(granular, Source, Live)",
    pass: granularSourceAfter?.value === 1,
    detail: `value=${granularSourceAfter?.value}`,
  });

  await bridge.removeNode(granularId);
  await refresh();

  // Limiter — Audio In + Audio Out, 4 params (see Source/Nodes/
  // LimiterProcessor.h); Lookahead round-trips as a whole-ms step.
  const limiterId = (await bridge.addNode("limiter", 100, 450, 0)).newNodeId;
  const limiterDesc = (await bridge.getGraphState()).nodes.find((n) => n.id === limiterId);
  const limiterKinds = limiterDesc?.ports.map((p) => `${p.kind}:${p.direction}`).join(",");
  const lookaheadParam = limiterDesc?.params.find((p) => p.id === 4);
  report({
    label: "addNode(limiter) spawns audio in + audio out + 4 params, stepped Lookahead",
    pass:
      limiterId > 0 &&
      limiterKinds === "audio:in,audio:out" &&
      limiterDesc?.params.length === 4 &&
      lookaheadParam?.stepped === true,
    detail: `id=${limiterId}, ports=${limiterKinds}, params=${limiterDesc?.params.length}`,
  });

  await bridge.setParam(limiterId, 4, 5);
  const lookaheadAfter = (await bridge.getGraphState()).nodes
    .find((n) => n.id === limiterId)
    ?.params.find((p) => p.id === 4);
  report({
    label: "setParam(limiter, Lookahead, 5 ms)",
    pass: lookaheadAfter?.value === 5,
    detail: `value=${lookaheadAfter?.value}`,
  });

  await bridge.removeNode(limiterId);
  await refresh();

  // Gate — Audio In + Sidechain + Audio Out, 8 params (see Source/Nodes/
  // GateProcessor.h); Mode round-trips to Expander.
  const gateId = (await bridge.addNode("gate", 100, 450, 0)).newNodeId;
  const gateDesc = (await bridge.getGraphState()).nodes.find((n) => n.id === gateId);
  const gatePorts = gateDesc?.ports.map((p) => `${p.name}:${p.direction}`).join(",");
  report({
    label: "addNode(gate) spawns Audio In + Sidechain + Audio Out + 8 params",
    pass: gateId > 0 && gatePorts === "Audio In:in,Sidechain:in,Audio Out:out" && gateDesc?.params.length === 8,
    detail: `id=${gateId}, ports=${gatePorts}, params=${gateDesc?.params.length}`,
  });

  await bridge.setParam(gateId, 8, 1);
  const gateModeAfter = (await bridge.getGraphState()).nodes
    .find((n) => n.id === gateId)
    ?.params.find((p) => p.id === 8);
  report({
    label: "setParam(gate, Mode, Expander)",
    pass: gateModeAfter?.value === 1,
    detail: `value=${gateModeAfter?.value}`,
  });

  await bridge.removeNode(gateId);
  await refresh();

  // Math — 2 Control In inputs + 1 Control Out (see Source/Nodes/
  // MathProcessor.h); a cable into In 1 starts at depth 1, addMathInput
  // grows to 3 inputs and removeMathInput shrinks back.
  const mathId = (await bridge.addNode("math", 100, 450, 0)).newNodeId;
  const mathLfoId = (await bridge.addNode("lfo", 0, 450, 0)).newNodeId;
  const mathDesc = (await bridge.getGraphState()).nodes.find((n) => n.id === mathId);
  const mathEdge = await bridge.connectEdge(mathLfoId, 1, mathId, 1);
  const mathEdgeState = await bridge.getEdgeState(mathEdge);
  report({
    label: "addNode(math) spawns 2 control ins + 1 control out, a cable into In 1 starts at depth 1",
    pass:
      mathId > 0 &&
      mathDesc?.ports.filter((p) => p.kind === "control" && p.direction === "in").length === 2 &&
      mathDesc?.ports.filter((p) => p.kind === "control" && p.direction === "out").length === 1 &&
      mathEdgeState?.edge.amount === 1,
    detail: `id=${mathId}, ports=${mathDesc?.ports.length}, amount=${mathEdgeState?.edge.amount}`,
  });

  const mathGrown = await bridge.addMathInput(mathId);
  const mathShrunk = await bridge.removeMathInput(mathId);
  const mathInsAfter = (await bridge.getGraphState()).nodes
    .find((n) => n.id === mathId)
    ?.ports.filter((p) => p.direction === "in").length;
  report({
    label: "addMathInput then removeMathInput round-trips to 2 inputs",
    pass: mathGrown !== false && mathShrunk !== false && mathInsAfter === 2,
    detail: `grown=${mathGrown !== false}, shrunk=${mathShrunk !== false}, ins=${mathInsAfter}`,
  });

  await bridge.removeNode(mathId);
  await bridge.removeNode(mathLfoId);
  await refresh();

  // Stereo Splitter/Merger — verify StereoSplitter spawns 1 audio in + 2
  // mono audio outs (Left/Right) with no params, StereoMerger spawns the
  // mirror image (2 mono audio ins + 1 audio out, no params), and that
  // wiring Splitter's Left/Right Out straight into Merger's Left/Right In
  // reaches the live graph on both the multi-OUTPUT-bus side and the
  // multi-INPUT-bus side at once — see Source/Nodes/StereoSplitterProcessor.h
  // / StereoMergerProcessor.h — then torn down immediately, same pattern the
  // 3-Band Splitter block above uses.
  const stereoSplitterId = (await bridge.addNode("stereosplitter", 100, 550, 0)).newNodeId;
  const afterStereoSplitterAdd = await bridge.getGraphState();
  const stereoSplitterDesc = afterStereoSplitterAdd.nodes.find((n) => n.id === stereoSplitterId);
  const stereoSplitterIn = stereoSplitterDesc?.ports.find((p) => p.direction === "in" && p.kind === "audio");
  const stereoSplitterOuts = stereoSplitterDesc?.ports.filter((p) => p.direction === "out") ?? [];
  report({
    label: "addNode(stereosplitter) spawns 1 audio in + 2 mono audio outs + 0 params",
    pass:
      stereoSplitterId > 0 &&
      stereoSplitterIn !== undefined &&
      stereoSplitterOuts.length === 2 &&
      stereoSplitterOuts.every((p) => p.channels === 1) &&
      stereoSplitterDesc?.params.length === 0,
    detail: `id=${stereoSplitterId}, outs=${stereoSplitterOuts.length}, params=${stereoSplitterDesc?.params.length}`,
  });

  const stereoMergerId = (await bridge.addNode("stereomerger", 400, 550, 0)).newNodeId;
  const afterStereoMergerAdd = await bridge.getGraphState();
  const stereoMergerDesc = afterStereoMergerAdd.nodes.find((n) => n.id === stereoMergerId);
  const stereoMergerIns = stereoMergerDesc?.ports.filter((p) => p.direction === "in" && p.kind === "audio") ?? [];
  const stereoMergerOut = stereoMergerDesc?.ports.find((p) => p.direction === "out");
  report({
    label: "addNode(stereomerger) spawns 2 mono audio ins + 1 audio out + 0 params",
    pass:
      stereoMergerId > 0 &&
      stereoMergerIns.length === 2 &&
      stereoMergerIns.every((p) => p.channels === 1) &&
      stereoMergerOut !== undefined &&
      stereoMergerDesc?.params.length === 0,
    detail: `id=${stereoMergerId}, ins=${stereoMergerIns.length}, params=${stereoMergerDesc?.params.length}`,
  });

  const leftEdge =
    stereoSplitterOuts[0] && stereoMergerIns[0]
      ? await bridge.connectEdge(stereoSplitterId, stereoSplitterOuts[0].id, stereoMergerId, stereoMergerIns[0].id)
      : 0;
  const rightEdge =
    stereoSplitterOuts[1] && stereoMergerIns[1]
      ? await bridge.connectEdge(stereoSplitterId, stereoSplitterOuts[1].id, stereoMergerId, stereoMergerIns[1].id)
      : 0;
  report({
    label: "connectEdge(stereosplitter Left/Right Out -> stereomerger Left/Right In) reaches the live graph",
    pass: leftEdge > 0 && rightEdge > 0,
    detail: `left=${leftEdge}, right=${rightEdge}`,
  });

  await bridge.removeNode(stereoSplitterId);
  await bridge.removeNode(stereoMergerId);
  await refresh();

  await bridge.moveNode(mixerId, 250, 350);
  const afterMove = await bridge.getGraphState();
  report({
    label: "moveNode(mixer, 250, 350)",
    pass: afterMove.nodes.find((n) => n.id === mixerId)?.y === 350,
    detail: `y=${afterMove.nodes.find((n) => n.id === mixerId)?.y}`,
  });
  report({ label: "canUndo after mutations", pass: afterMove.canUndo, detail: String(afterMove.canUndo) });
  await refresh();

  await bridge.undo();
  const afterUndo = await bridge.getGraphState();
  report({
    label: "undo() reverts the move",
    pass: afterUndo.nodes.find((n) => n.id === mixerId)?.y === 300,
    detail: `y=${afterUndo.nodes.find((n) => n.id === mixerId)?.y}, expected 300`,
  });

  await bridge.redo();
  const afterRedo = await bridge.getGraphState();
  const redoneEdge = afterRedo.edges.find((e) => e.id === edge2);
  report({
    label: "redo() reapplies the move, same edge id survives",
    pass: afterRedo.nodes.find((n) => n.id === mixerId)?.y === 350 && redoneEdge !== undefined,
    detail: `y=${afterRedo.nodes.find((n) => n.id === mixerId)?.y}, edge2 present=${redoneEdge !== undefined}`,
  });
  await refresh();

  await bridge.disconnectEdge(edge2);
  await bridge.removeNode(mixerId);
  await refresh();

  // Drop on wire: one bridge call, one undo step, moved node included.
  const spliceFrom = (await bridge.addNode("gain", 100, 700, 0)).newNodeId;
  const spliceTo = (await bridge.addNode("gain", 500, 700, 0)).newNodeId;
  const spliceNode = (await bridge.addNode("gain", 300, 900, 0)).newNodeId;
  const spliceWire = await bridge.connectEdge(spliceFrom, 2, spliceTo, 1);
  const spliceLegs = await bridge.spliceNodeOntoEdge(
    spliceNode,
    spliceWire,
    1,
    2,
    [{ nodeId: spliceNode, x: 300, y: 700 }],
    false
  );
  const afterSplice = await bridge.getGraphState();
  report({
    label: "spliceNodeOntoEdge replaces the wire with two legs and applies the move",
    pass:
      spliceLegs != null &&
      !afterSplice.edges.some((e) => e.id === spliceWire) &&
      afterSplice.edges.some((e) => e.id === spliceLegs.firstEdgeId) &&
      afterSplice.edges.some((e) => e.id === spliceLegs.secondEdgeId) &&
      afterSplice.nodes.find((n) => n.id === spliceNode)?.y === 700,
    detail: `legs=${JSON.stringify(spliceLegs)}`,
  });

  await bridge.undo();
  const afterSpliceUndo = await bridge.getGraphState();
  report({
    label: "one undo() reverts the whole drop on wire",
    pass:
      afterSpliceUndo.edges.some((e) => e.id === spliceWire) &&
      !afterSpliceUndo.edges.some((e) => e.toNode === spliceNode || e.fromNode === spliceNode) &&
      afterSpliceUndo.nodes.find((n) => n.id === spliceNode)?.y === 900,
    detail: `y=${afterSpliceUndo.nodes.find((n) => n.id === spliceNode)?.y}`,
  });

  // A multi-node drag is one undo step too.
  await bridge.moveNodes([
    { nodeId: spliceFrom, x: 110, y: 710 },
    { nodeId: spliceTo, x: 510, y: 710 },
  ]);
  const afterMoveNodes = await bridge.getGraphState();
  await bridge.undo();
  const afterMoveNodesUndo = await bridge.getGraphState();
  report({
    label: "moveNodes moves every node, one undo() reverts them all",
    pass:
      afterMoveNodes.nodes.find((n) => n.id === spliceFrom)?.x === 110 &&
      afterMoveNodes.nodes.find((n) => n.id === spliceTo)?.x === 510 &&
      afterMoveNodesUndo.nodes.find((n) => n.id === spliceFrom)?.x === 100 &&
      afterMoveNodesUndo.nodes.find((n) => n.id === spliceTo)?.x === 500,
    detail: `from x=${afterMoveNodesUndo.nodes.find((n) => n.id === spliceFrom)?.x}, to x=${afterMoveNodesUndo.nodes.find((n) => n.id === spliceTo)?.x}`,
  });

  await bridge.removeNode(spliceFrom);
  await bridge.removeNode(spliceTo);
  await bridge.removeNode(spliceNode);
  await refresh();

  // Node grouping — same "exercise the real bridge path, then tear down
  // before the final node/edge counts below" pattern the LFO/modulation
  // steps above already use.
  const groupMember1 = (await bridge.addNode("gain", 100, 500, 0)).newNodeId;
  const groupMember2 = (await bridge.addNode("gain", 300, 500, 0)).newNodeId;

  // createGroup now returns a GraphDelta (+ groupId) rather than a bare id —
  // see GraphBridge::handleCreateGroup's own comment — extracted here so
  // every downstream assertion below can keep treating groupId as a number.
  const groupCreateResult = await bridge.createGroup([groupMember1, groupMember2], "SelfTest Group");
  const groupId = groupCreateResult?.groupId ?? 0;
  const afterCreateGroup = await bridge.getGraphState();
  const groupDesc = afterCreateGroup.nodes.find((n) => n.id === groupId);
  const groupInput = afterCreateGroup.nodes.find((n) => n.kind === "groupInput" && n.parentGroupId === groupId);
  const groupOutput = afterCreateGroup.nodes.find((n) => n.kind === "groupOutput" && n.parentGroupId === groupId);
  report({
    label: "createGroup collapses two nodes into a Group + auto-created Group Input/Output",
    pass:
      groupId > 0 &&
      groupDesc?.name === "SelfTest Group" &&
      groupInput !== undefined &&
      groupOutput !== undefined &&
      afterCreateGroup.nodes.find((n) => n.id === groupMember1)?.parentGroupId === groupId &&
      afterCreateGroup.nodes.find((n) => n.id === groupMember2)?.parentGroupId === groupId,
    detail: `groupId=${groupId}, groupInput=${groupInput?.id}, groupOutput=${groupOutput?.id}`,
  });

  const addPortPatch = groupInput ? await bridge.addGroupPort(groupInput.id, "audio", "Test Port") : 0;
  const groupPortId = addPortPatch ? addPortPatch.portId : 0;
  const afterAddPort = await bridge.getGraphState();
  const ioPort = afterAddPort.nodes.find((n) => n.id === groupInput?.id)?.ports[0];
  const mirroredPort = afterAddPort.nodes.find((n) => n.id === groupId)?.ports[0];
  report({
    label: "addGroupPort mirrors a new port from Group Input onto the parent Group",
    pass:
      groupPortId > 0 &&
      ioPort?.name === "Test Port" &&
      mirroredPort?.id === ioPort?.id &&
      // The NodePatch must carry the parent Group too, or the canvas misses its mirrored port.
      addPortPatch !== 0 &&
      addPortPatch.extraNodes.some((n) => n.id === groupId && n.ports.length === 1),
    detail: `portId=${groupPortId}, ioPort=${ioPort?.name}, mirroredPortId=${mirroredPort?.id}`,
  });

  const renameOk = await bridge.renameGroup(groupId, "Renamed Group");
  const afterRename = await bridge.getGraphState();
  report({
    label: "renameGroup renames the Group node",
    pass: renameOk && afterRename.nodes.find((n) => n.id === groupId)?.name === "Renamed Group",
    detail: `name=${afterRename.nodes.find((n) => n.id === groupId)?.name}`,
  });

  // Generic node rename — unlike renameGroup above, works on any node kind
  // (here the plain Gain node created at the very start of this script).
  const renameNodeOk = await bridge.renameNode(gainId, "Kick Bus");
  const afterRenameNode = await bridge.getGraphState();
  report({
    label: "renameNode renames an ordinary (non-Group/Macro) node",
    pass: renameNodeOk && afterRenameNode.nodes.find((n) => n.id === gainId)?.name === "Kick Bus",
    detail: `name=${afterRenameNode.nodes.find((n) => n.id === gainId)?.name}`,
  });

  const removePortOk = groupInput ? (await bridge.removeGroupPort(groupInput.id, groupPortId)) !== false : false;
  const afterRemovePort = await bridge.getGraphState();
  report({
    label: "removeGroupPort drops the port from both the Group Input and the Group's mirrored list",
    pass:
      removePortOk &&
      (afterRemovePort.nodes.find((n) => n.id === groupInput?.id)?.ports.length ?? -1) === 0 &&
      (afterRemovePort.nodes.find((n) => n.id === groupId)?.ports.length ?? -1) === 0,
    detail: `ok=${removePortOk}`,
  });

  const ungroupDelta = await bridge.ungroupNode(groupId);
  const afterUngroup = await bridge.getGraphState();
  report({
    label: "ungroupNode promotes members to root and removes the group's own Group Input/Output",
    pass:
      !!ungroupDelta &&
      ungroupDelta.removedNodeIds.includes(groupId) &&
      ungroupDelta.reparented.some((r) => r.id === groupMember1 && r.parentGroupId === 0) &&
      !afterUngroup.nodes.some((n) => n.id === groupId) &&
      !afterUngroup.nodes.some((n) => n.id === groupInput?.id || n.id === groupOutput?.id) &&
      afterUngroup.nodes.find((n) => n.id === groupMember1)?.parentGroupId === 0,
    detail: `ok=${!!ungroupDelta}, removed=${ungroupDelta?.removedNodeIds.join(",")}`,
  });

  await bridge.removeNode(groupMember1);
  await bridge.removeNode(groupMember2);
  await refresh();

  // Node presets — savePreset/listPresets/addNodeFromPreset/renamePreset/
  // deletePreset exercised end-to-end through the real bridge, same
  // "exercise then clean up before final counts" pattern as every step
  // above. Writes to (and cleans up from) the REAL per-machine presets
  // folder (PresetListing::presetsRootFolder()) — there's no test-mode
  // override at the bridge boundary, unlike the C++ unit tests' own
  // TempPresetsRoot.
  const presetSourceId = (await bridge.addNode("gain", 100, 550, 0)).newNodeId;
  await bridge.setParam(presetSourceId, 1, 0.42);
  await bridge.renameNode(presetSourceId, "Preset Source");
  await refresh();

  const saveResult = await bridge.savePreset(presetSourceId);
  report({
    label: "savePreset captures a node's current state to a new file",
    pass: saveResult.ok && saveResult.path.length > 0,
    detail: `ok=${saveResult.ok}, name=${saveResult.name}, error=${saveResult.error}`,
  });

  const listed = await bridge.listPresets("gain", false);
  const listedEntry = listed.find((p) => p.path === saveResult.path);
  report({
    label: "listPresets finds the just-saved preset under its NodeKind group",
    pass: listedEntry !== undefined && listedEntry.name === saveResult.name,
    detail: `found=${listedEntry !== undefined}, count=${listed.length}`,
  });

  const presetDelta = await bridge.addNodeFromPreset(saveResult.path, 300, 550, 0);
  const presetNodeId = presetDelta ? presetDelta.newNodeId : 0;
  const afterPresetCreate = await bridge.getGraphState();
  const presetNode = afterPresetCreate.nodes.find((n) => n.id === presetNodeId);
  // Float32-on-the-C++-side tolerance, not exact-equal — 0.42 round-trips as
  // 0.419999986886978 through ParamDescriptor::defaultValue's `float`
  // (see ParamDescriptor's own comment on that field), same reason the C++
  // unit tests use expectWithinAbsoluteError rather than ==.
  const paramMatches = Math.abs((presetNode?.params[0]?.value ?? -1) - 0.42) < 0.001;
  report({
    label: "addNodeFromPreset creates a node pre-loaded with the captured param + label",
    pass: presetNodeId > 0 && paramMatches && presetNode?.name === "Preset Source",
    detail: `newId=${presetNodeId}, param=${presetNode?.params[0]?.value}, name=${presetNode?.name}`,
  });

  const renamePresetOk = await bridge.renamePreset(saveResult.path, "SelfTest Renamed Preset");
  const listedAfterRename = await bridge.listPresets("gain", false);
  const renamedEntry = listedAfterRename.find((p) => p.path === saveResult.path);
  report({
    label: "renamePreset changes the preset's display name, not its path",
    pass: renamePresetOk && renamedEntry?.name === "SelfTest Renamed Preset",
    detail: `ok=${renamePresetOk}, name=${renamedEntry?.name}`,
  });

  const deletePresetOk = await bridge.deletePreset(saveResult.path);
  const listedAfterDelete = await bridge.listPresets("gain", false);
  report({
    label: "deletePreset removes the file",
    pass: deletePresetOk && !listedAfterDelete.some((p) => p.path === saveResult.path),
    detail: `ok=${deletePresetOk}, stillListed=${listedAfterDelete.some((p) => p.path === saveResult.path)}`,
  });

  await bridge.removeNode(presetSourceId);
  await bridge.removeNode(presetNodeId);
  await refresh();

  // Overview panel — setNodeInOverview/setOverviewNodePosition exercised
  // through the real bridge, same "exercise then clean up before the final
  // counts below" pattern every section above uses. This drives the same
  // data round trip OverviewCanvas.tsx's own rendering ultimately reads
  // (data.inOverview/overviewX/overviewY on the node's descriptor) rather
  // than mounting that component itself — a bridge-level script has no
  // React tree to assert against, only what getGraphState() reports.
  const overviewTestId = (await bridge.addNode("gain", 100, 600, 0)).newNodeId;

  const addedToOverview = await bridge.setNodeInOverview(overviewTestId, true);
  const afterAddOverview = await bridge.getGraphState();
  const overviewNodeAfterAdd = afterAddOverview.nodes.find((n) => n.id === overviewTestId);
  report({
    label: "setNodeInOverview(true) marks a node as referenced in the Overview",
    pass: addedToOverview && overviewNodeAfterAdd?.inOverview === true,
    detail: `ok=${addedToOverview}, inOverview=${overviewNodeAfterAdd?.inOverview}`,
  });

  const movedInOverview = await bridge.setOverviewNodePosition(overviewTestId, 77, 88);
  const afterMoveOverview = await bridge.getGraphState();
  const overviewNodeAfterMove = afterMoveOverview.nodes.find((n) => n.id === overviewTestId);
  report({
    label: "setOverviewNodePosition persists the Overview-local position through a refresh",
    pass:
      movedInOverview &&
      overviewNodeAfterMove?.overviewX === 77 &&
      overviewNodeAfterMove?.overviewY === 88,
    detail: `ok=${movedInOverview}, x=${overviewNodeAfterMove?.overviewX}, y=${overviewNodeAfterMove?.overviewY}`,
  });

  const removedFromOverview = await bridge.setNodeInOverview(overviewTestId, false);
  const afterRemoveOverview = await bridge.getGraphState();
  const overviewNodeAfterRemove = afterRemoveOverview.nodes.find((n) => n.id === overviewTestId);
  report({
    label: "setNodeInOverview(false) drops the reference; the real node is untouched",
    pass:
      removedFromOverview &&
      !overviewNodeAfterRemove?.inOverview &&
      overviewNodeAfterRemove !== undefined,
    detail: `ok=${removedFromOverview}, inOverview=${overviewNodeAfterRemove?.inOverview}, nodeStillExists=${overviewNodeAfterRemove !== undefined}`,
  });

  await bridge.removeNode(overviewTestId);
  await refresh();

  // AudioLoop editor Tier 1 (§5.3) — the six new per-clip fields, the two
  // new per-track flags, and a split's resulting clip count, all driven
  // through the real setAudioLoopTracks bridge call. There is no frontend
  // unit-test harness in this repo, so this is how AudioLoopEditor.tsx's own
  // edits get covered: the panel's gestures (gain knob, fade handles, `S`,
  // the track M toggle) all funnel into exactly this one call with exactly
  // this shape, so asserting the shape round-trips is asserting the panel's
  // whole commit path works — JS -> handleSetAudioLoopTracks -> descriptor
  // -> ProjectState -> getGraphState.
  //
  // No real sample file is needed: an unresolvable samplePath leaves the
  // clip silent at the audio layer (resolveAudioLoopTracks logs and moves
  // on) but round-trips through the descriptor/persistence layers
  // identically to a real one, which is what's under test here.
  const loopId = (await bridge.addNode("audioLoop", 100, 700, 0)).newNodeId;
  report({ label: "addNode(audioLoop)", pass: loopId > 0, detail: `id=${loopId}` });

  const addedLoopTrack = await bridge.addAudioLoopTrack(loopId);
  report({
    label: "addAudioLoopTrack grows the node to two tracks",
    pass: !!addedLoopTrack,
    detail: `ok=${!!addedLoopTrack}`,
  });
  await refresh();

  // One clip, gain and both fades set — the state the inspector's Gain knob
  // and Fade In/Out fields produce.
  const loopClip = {
    samplePath: "C:\\loom-selftest-missing.wav",
    startBeat: 2,
    lengthBeats: 8,
    sourceOffsetSeconds: 0.25,
    stretchMode: 0,
    stretchBpm: 0,
    reversed: false,
    pitchSemitones: 0,
    gainDb: -6,
    fadeInBeats: 1,
    fadeInCurve: 0.4142,
    fadeOutBeats: 2,
    fadeOutCurve: -0.25,
    muted: false,
  };
  await bridge.setAudioLoopTracks(
    loopId,
    [
      { clips: [loopClip], muted: false, soloed: false },
      { clips: [], muted: false, soloed: false },
    ],
    16
  );
  const afterLoopClip = await bridge.getGraphState();
  const loopAfterClip = afterLoopClip.nodes.find((n) => n.id === loopId);
  const storedClip = loopAfterClip?.audioLoopTracks?.[0]?.clips?.[0];
  // Doubles all the way down on both sides of the bridge (unlike a
  // ParamDescriptor's float), so these compare exactly — no tolerance
  // needed, unlike the preset section above.
  report({
    label: "setAudioLoopTracks round-trips a clip's gain and both fade length/curve pairs",
    pass:
      storedClip?.gainDb === -6 &&
      storedClip?.fadeInBeats === 1 &&
      storedClip?.fadeInCurve === 0.4142 &&
      storedClip?.fadeOutBeats === 2 &&
      storedClip?.fadeOutCurve === -0.25 &&
      storedClip?.muted === false,
    detail: `gainDb=${storedClip?.gainDb}, fadeIn=${storedClip?.fadeInBeats}/${storedClip?.fadeInCurve}, fadeOut=${storedClip?.fadeOutBeats}/${storedClip?.fadeOutCurve}, muted=${storedClip?.muted}`,
  });

  // The `S` split at beat 6, written out exactly as AudioLoopEditor.tsx's
  // own split formula produces it (spec §4.2): A keeps the fade-in and
  // loses its fade-out, B keeps the fade-out and loses its fade-in, and
  // everything else carries to both halves. This asserts the resulting
  // SHAPE survives the bridge — the formula itself lives in the panel and
  // has no bridge call of its own to drive.
  const splitBeat = 6;
  const splitA = { ...loopClip, lengthBeats: splitBeat - loopClip.startBeat, fadeOutBeats: 0, fadeOutCurve: 0 };
  const splitB = {
    ...loopClip,
    startBeat: splitBeat,
    lengthBeats: loopClip.startBeat + loopClip.lengthBeats - splitBeat,
    // 4 timeline beats consumed at the project's own 120bpm secondsPerBeat
    // (0.5), since this clip is Natural/unstretched — the same
    // effectiveStretchSecondsPerBeat the panel uses.
    sourceOffsetSeconds: loopClip.sourceOffsetSeconds + (splitBeat - loopClip.startBeat) * 0.5,
    fadeInBeats: 0,
    fadeInCurve: 0,
  };
  await bridge.setAudioLoopTracks(
    loopId,
    [
      { clips: [splitA, splitB], muted: false, soloed: false },
      { clips: [], muted: true, soloed: false },
    ],
    16
  );
  const afterSplit = await bridge.getGraphState();
  const loopAfterSplit = afterSplit.nodes.find((n) => n.id === loopId);
  const splitTrack = loopAfterSplit?.audioLoopTracks?.[0];
  const mutedTrack = loopAfterSplit?.audioLoopTracks?.[1];
  report({
    label: "a split commits two clips whose spans abut, A keeping the fade-in and B the fade-out",
    pass:
      splitTrack?.clips.length === 2 &&
      splitTrack?.clips[0].lengthBeats === 4 &&
      splitTrack?.clips[0].fadeOutBeats === 0 &&
      splitTrack?.clips[0].fadeInBeats === 1 &&
      splitTrack?.clips[1].startBeat === 6 &&
      splitTrack?.clips[1].lengthBeats === 4 &&
      splitTrack?.clips[1].fadeInBeats === 0 &&
      splitTrack?.clips[1].fadeOutBeats === 2 &&
      splitTrack?.clips[1].sourceOffsetSeconds === 2.25,
    detail: `clips=${splitTrack?.clips.length}, A=[${splitTrack?.clips[0]?.startBeat}+${splitTrack?.clips[0]?.lengthBeats}, fades ${splitTrack?.clips[0]?.fadeInBeats}/${splitTrack?.clips[0]?.fadeOutBeats}], B=[${splitTrack?.clips[1]?.startBeat}+${splitTrack?.clips[1]?.lengthBeats}, fades ${splitTrack?.clips[1]?.fadeInBeats}/${splitTrack?.clips[1]?.fadeOutBeats}, off ${splitTrack?.clips[1]?.sourceOffsetSeconds}]`,
  });
  report({
    label: "a track's own muted flag round-trips alongside its clips",
    pass: mutedTrack?.muted === true && mutedTrack?.soloed === false && splitTrack?.muted === false,
    detail: `track2 muted=${mutedTrack?.muted}, soloed=${mutedTrack?.soloed}, track1 muted=${splitTrack?.muted}`,
  });

  // Persistence layer: the same fields must survive the ValueTree, not just
  // the in-memory descriptor the getGraphState calls above read back.
  const loopXml = await bridge.dumpProjectXml();
  report({
    label: "the new clip/track fields reach the project ValueTree",
    // Attribute NAMES, not formatted values — juce::var's own double-to-
    // string formatting is not something this script should pin down (the
    // getGraphState assertions above already cover the values themselves).
    // trackMuted is the one exception: a bool var writes as exactly "1",
    // and it's the flag with no other assertion proving it reached the tree.
    pass:
      loopXml.includes("clipGainDb") &&
      loopXml.includes("clipFadeInBeats") &&
      loopXml.includes("clipFadeOutCurve") &&
      loopXml.includes("clipMuted") &&
      loopXml.includes('trackMuted="1"'),
    detail: `gainDb=${loopXml.includes("clipGainDb")}, fadeIn=${loopXml.includes("clipFadeInBeats")}, fadeOutCurve=${loopXml.includes("clipFadeOutCurve")}, clipMuted=${loopXml.includes("clipMuted")}, trackMuted=${loopXml.includes('trackMuted="1"')}`,
  });

  await bridge.removeNode(loopId);
  await refresh();

  const final = await bridge.getGraphState();
  const expectedNodes = baselineNodes + 3;   // gain, pan, output — the mixer was removed
  const expectedEdges = baselineEdges + 1;   // gain -> pan; the other two went with the mixer
  report({
    label: "final state: 3 surviving nodes (mixer removed, output remains) and 1 edge, on top of the starting graph",
    pass: final.nodes.length === expectedNodes && final.edges.length === expectedEdges,
    detail: `nodes=${final.nodes.length} (expected ${expectedNodes}), edges=${final.edges.length} (expected ${expectedEdges})`,
  });

  const xml = await bridge.dumpProjectXml();
  const nodeTagCount = (xml.match(/<Node /g) ?? []).length;
  report({
    label: "dumpProjectXml matches getGraphState node count",
    pass: nodeTagCount === final.nodes.length,
    detail: `xml has ${nodeTagCount} <Node> tags, getGraphState has ${final.nodes.length}`,
  });

  // Runs after the final-state checks above on purpose: its two switches
  // stay in the project, so the run ends with the Arrangement panel open on
  // a few markers, clips and lanes for selftest.png.
  await runSwitchInputPatchSelfTest(report);
  await runMeterSelfTest(report, refresh);
  await runFreezeSelfTest(report, refresh);
  await runArrangementSelfTest(report, refresh);
  await runFileBrowserSelfTest(report);

  return xml;
}

// Meter node. Display params (View, Scale...) are view state: saved, never an
// undo step. And the node's session keeps latches and histories with no view
// mounted at all, which is what a tab switch does to a view.
async function runMeterSelfTest(report: (r: StepResult) => void, refresh: () => Promise<void>) {
  const VIEW = 603;
  const SCALE = 600;
  const meterId = (await bridge.addNode("meter", 900, 600, 0)).newNodeId;
  await refresh();
  await bridge.setParam(meterId, VIEW, 3);
  await bridge.setParam(meterId, SCALE, 1);
  await bridge.undo();
  const afterUndo = await bridge.getGraphState();
  report({
    label: "Meter View and Scale writes add no undo step",
    pass: !afterUndo.nodes.some((n) => n.id === meterId),
    detail: "one undo after addNode + two display writes should remove the Meter",
  });
  await bridge.redo();
  const afterRedo = await bridge.getGraphState();
  const view = afterRedo.nodes.find((n) => n.id === meterId)?.params.find((p) => p.id === VIEW)?.value;
  report({ label: "Meter View is still saved after undo/redo", pass: view === 3, detail: `View = ${view}` });
  await bridge.removeNode(meterId);
  await refresh();

  // A node id the graph never has, so the session is dropped on release.
  const fakeId = 987654321;
  const base: MeterNodeLiveState = {
    peakLeft: 0.5, peakRight: 0.5, rmsLeft: 0.1, rmsRight: 0.1, truePeakLeft: 0.5, truePeakRight: 0.5, truePeakMax: 0.5, levelLeft: 0.5, levelRight: 0.5,
    clipCount: 2, lufsMomentary: -14, lufsShortTerm: -14, lufsIntegrated: -14, loudnessRange: 3, correlation: 1, width: 0,
  };
  const push = (m: MeterNodeLiveState) => liveStore.publish("meterNodeState", { ...liveStore.getChannel("meterNodeState"), [fakeId]: m });
  const release = retainMeterSession(fakeId);
  push(base);
  const session = getMeterSession(fakeId);
  const maxAfterLoud = session.level.maxPeakDb;
  push({ ...base, peakLeft: 0.1, peakRight: 0.1, clipCount: 3, lufsShortTerm: -20 });
  report({
    label: "Meter session latches max peak with no view mounted",
    pass: Math.abs(maxAfterLoud - -6.02) < 0.05 && session.level.maxPeakDb === maxAfterLoud,
    detail: `max ${maxAfterLoud.toFixed(2)} then ${session.level.maxPeakDb.toFixed(2)}`,
  });
  report({
    label: "Meter session counts clips from its first reading",
    pass: session.level.text[7] === "1",
    detail: `clip readout "${session.level.text[7]}"`,
  });
  const newest = loudnessAt(session.loudness, LOUDNESS_BUCKETS - 1);
  report({ label: "Meter session records short-term loudness", pass: newest === -20, detail: `newest bucket ${newest}` });
  release();
  report({ label: "Meter session is dropped once its node is gone", pass: !hasMeterSession(fakeId), detail: "" });
  const { [fakeId]: _gone, ...rest } = liveStore.getChannel("meterNodeState") as Record<number, MeterNodeLiveState>;
  liveStore.publish("meterNodeState", rest);
}

// Audio Clips inputs: add/remove/rename return a NodePatch (the one node's
// fresh descriptor plus the wires the edit dropped), not a bool, so the
// store patches one node instead of refetching the graph. Also checks that
// an exact duplicate wire is refused. Cleans up after itself.
// Every Files tab native call, through the real bridge. The disk side is
// covered by FileBrowserListingTests/ProjectFileContentsTests, what matters
// here is that the async replies come back and bad input fails cleanly.
async function runFileBrowserSelfTest(report: (r: StepResult) => void) {
  const missing = "C:\loom-selftest-missing\nothing";

  const roots = await bridge.listFileFolder("", false);
  report({
    label: "listFileFolder lists the pinned Records root, tagged as a folder",
    pass: roots.some((e) => e.isRecordsFolder && e.kind === "folder"),
    detail: `${roots.length} root(s)`,
  });

  const first = bridge.searchFiles("loom selftest first");
  const second = bridge.searchFiles("loom selftest second");
  const [replaced, latest] = await Promise.all([first, second]);
  report({
    label: "searchFiles answers both calls and only the newest counts",
    pass: !latest.cancelled && Array.isArray(latest.entries),
    detail: `first cancelled=${replaced.cancelled}, latest ${latest.entries.length} entries`,
  });

  const contents = await bridge.listProjectContents(`${missing}.loomproj`);
  report({ label: "listProjectContents answers null for a missing project", pass: contents === null, detail: String(contents) });

  const imported = await bridge.importProjectNodes(`${missing}.loomproj`, [1], 0, 0, 0);
  report({ label: "importProjectNodes answers null for a missing project", pass: imported === null, detail: String(imported) });

  const midi = await bridge.addPianoRollFromMidi(`${missing}.mid`, 0, 0, 0);
  report({ label: "addPianoRollFromMidi answers 0 for a missing file", pass: midi === 0, detail: String(midi) });
}

// Subgraph freeze through the real app: the device really detaches for
// the render and reattaches, the frozen loop must be audible on the wire
// leaving the target while the transport plays, and the lock, undo, redo
// and Unfreeze must all round trip. Cleans up after itself.
async function runFreezeSelfTest(report: (r: StepResult) => void, refresh: () => Promise<void>) {
  const pr = (await bridge.addNode("pianoroll", 100, 900, 0)).newNodeId;
  const osc = (await bridge.addNode("oscillator", 400, 900, 0)).newNodeId;
  const gain = (await bridge.addNode("gain", 700, 900, 0)).newNodeId;
  const sink = (await bridge.addNode("gain", 1000, 900, 0)).newNodeId;
  const portOf = async (id: number, kind: string, direction: string) =>
    (await bridge.getGraphState()).nodes
      .find((n) => n.id === id)
      ?.ports.find((p) => p.kind === kind && p.direction === direction)?.id ?? 0;

  await bridge.connectEdge(pr, await portOf(pr, "midi", "out"), osc, await portOf(osc, "midi", "in"));
  const oscToGain = await bridge.connectEdge(osc, await portOf(osc, "audio", "out"), gain, await portOf(gain, "audio", "in"));
  const gainToSink = await bridge.connectEdge(gain, await portOf(gain, "audio", "out"), sink, await portOf(sink, "audio", "in"));
  await bridge.setPianoRollNotes(pr, [{ pitch: 60, startBeat: 0, lengthBeats: 4, velocity: 0.9 }], 4);
  await refresh();

  // Multi-selection Freeze picks each selected chain's last node.
  const { nodes: storeNodes, edges: storeEdges } = useGraphStore.getState();
  const chainTargets = freezeTargets([pr, osc, gain], storeNodes, storeEdges);
  const skipTargets = freezeTargets([osc, sink], storeNodes, storeEdges);
  report({
    label: "multi-selection freeze targets each selected chain's last node",
    pass: chainTargets.join() === String(gain) && skipTargets.join() === String(sink),
    detail: `chain=${chainTargets} skip=${skipTargets}`,
  });

  const result = await bridge.freezeNode(gain, 1, 1);
  await refresh();
  const state = await bridge.getGraphState();
  const byId = (id: number) => state.nodes.find((n) => n.id === id);
  report({
    label: "freezeNode renders the chain and freezes the target plus its exclusive upstream",
    pass:
      result.ok &&
      byId(gain)?.frozenBy === gain &&
      byId(gain)?.freeze?.bars === 1 &&
      byId(gain)?.freeze?.missing === false &&
      byId(osc)?.frozenBy === gain &&
      byId(pr)?.frozenBy === gain &&
      byId(sink)?.frozenBy === undefined,
    detail: `ok=${result.ok} error=${result.error} gain=${JSON.stringify(byId(gain)?.freeze)} osc=${byId(osc)?.frozenBy}`,
  });

  const wrapper = document.querySelector(`.react-flow__node[data-id="${gain}"]`);
  report({
    label: "the frozen target gets the freeze classes on its canvas wrapper",
    pass: !!wrapper?.classList.contains("node--freeze-target") && !!wrapper?.classList.contains("node--frozen"),
    detail: wrapper ? wrapper.className : "no wrapper",
  });

  const gainParam = byId(gain)?.params[0];
  if (gainParam) await bridge.setParam(gain, gainParam.id, gainParam.value + 3);
  const disconnected = await bridge.disconnectEdge(oscToGain);
  const after = (await bridge.getGraphState()).nodes.find((n) => n.id === gain);
  report({
    label: "a frozen node refuses param edits and losing its input wire",
    pass: !!gainParam && after?.params[0].value === gainParam.value && disconnected === false,
    detail: `param ${gainParam?.value} -> ${after?.params[0].value}, disconnect=${disconnected}`,
  });

  // Play and listen on the wire the player now feeds.
  let peak = 0;
  const stopListening = bridge.onMeterUpdate((e) => {
    const i = e.ids.indexOf(gainToSink);
    if (i >= 0) peak = Math.max(peak, e.level[i]);
  });
  await bridge.play();
  await new Promise((r) => setTimeout(r, 800));
  await bridge.stop();
  stopListening();
  report({
    label: "the frozen loop is audible on the target's output wire while playing",
    pass: peak > 0.01,
    detail: `peak=${peak.toFixed(4)}`,
  });

  await bridge.undo();
  const undone = (await bridge.getGraphState()).nodes.find((n) => n.id === gain);
  await bridge.redo();
  const redone = (await bridge.getGraphState()).nodes.find((n) => n.id === gain);
  const unfrozen = await bridge.unfreezeNode(gain);
  await refresh();
  const final = await bridge.getGraphState();
  report({
    label: "undo and redo round trip the freeze, and Unfreeze clears the whole set",
    pass:
      undone?.frozenBy === undefined &&
      redone?.frozenBy === gain &&
      unfrozen &&
      final.nodes.every((n) => n.frozenBy === undefined) &&
      !document.querySelector(`.react-flow__node[data-id="${gain}"]`)?.classList.contains("node--frozen"),
    detail: `undone=${undone?.frozenBy} redone=${redone?.frozenBy} unfrozen=${unfrozen}`,
  });

  for (const id of [sink, gain, osc, pr]) await bridge.removeNode(id);
  await refresh();
}

async function runSwitchInputPatchSelfTest(report: (r: StepResult) => void) {
  const sw = (await bridge.addNode("audioSwitch", 400, 600, 0)).newNodeId;
  const gain = (await bridge.addNode("gain", 100, 600, 0)).newNodeId;
  const added = await bridge.addAudioSwitchInput(sw);
  const audioIns = (patch: typeof added) =>
    patch ? patch.node.ports.filter((p) => p.kind === "audio" && p.direction === "in").map((p) => p.id) : [];
  const gainOut = (await bridge.getGraphState()).nodes
    .find((n) => n.id === gain)
    ?.ports.find((p) => p.kind === "audio" && p.direction === "out");
  const edge = await bridge.connectEdge(gain, gainOut?.id ?? 0, sw, 2);
  const duplicate = await bridge.connectEdge(gain, gainOut?.id ?? 0, sw, 2);
  const removed = await bridge.removeAudioSwitchInput(sw, 2);
  const renamed = await bridge.renameSwitchInput(sw, 1, "Couplet");
  report({
    label: "Audio Clips add/remove/rename return a NodePatch, and a duplicate wire is refused",
    pass:
      !!added &&
      added.node.id === sw &&
      audioIns(added).includes(2) &&
      bridge.edgeConnectSucceeded(edge) &&
      !bridge.edgeConnectSucceeded(duplicate) &&
      !!removed &&
      !audioIns(removed).includes(2) &&
      audioIns(removed).length === audioIns(added).length - 1 &&
      removed.removedEdgeIds.includes(edge) &&
      !!renamed &&
      renamed.node.ports.find((p) => p.id === 1 && p.direction === "in")?.name === "Couplet",
    detail: `added=${audioIns(added)}, edge=${edge}, dup=${duplicate}, removed=${audioIns(removed)} dropped=${
      removed ? removed.removedEdgeIds : "-"
    }, renamed=${renamed ? renamed.node.ports.find((p) => p.id === 1)?.name : "-"}`,
  });
  await bridge.removeNode(sw);
  await bridge.removeNode(gain);
}

// Arrangement panel: the five bridge functions through the real
// JS -> native -> ProjectController chain, plus undo/redo of an edit.
async function runArrangementSelfTest(report: (r: StepResult) => void, refresh: () => Promise<void>) {
  const midiId = (await bridge.addNode("midiSwitch", 700, 80, 0)).newNodeId;
  const audioId = (await bridge.addNode("audioSwitch", 700, 320, 0)).newNodeId;
  await bridge.renameNode(midiId, "Drums");
  await bridge.renameNode(audioId, "Pads");

  const lane1 = await bridge.setNodeInArrangement(midiId, true);
  const lane2 = await bridge.setNodeInArrangement(audioId, true);
  const added = lane2?.arrangement;
  report({
    label: "setNodeInArrangement adds one lane per switch, each with one Auto clip over the default song end",
    pass:
      !!lane1?.ok &&
      !!lane2?.ok &&
      added?.lanes.length === 2 &&
      added.songEnd === 32 &&
      added.lanes.every((l) => l.clips.length === 1 && l.clips[0].kind === "auto" && l.clips[0].length === 32),
    detail: `lanes=${added?.lanes.map((l) => `${l.nodeId}:${l.clips.length}`).join(",")}, songEnd=${added?.songEnd}`,
  });

  let id = 100;
  const clip = (name: string, colour: string, start: number, length: number, kind: ArrangementClip["kind"], port = 0): ArrangementClip => ({
    id: id++,
    name,
    colour,
    start,
    length,
    kind,
    port,
    points: [],
  });
  const next: Arrangement = {
    ...(added ?? EMPTY_ARRANGEMENT),
    lanes: [
      {
        kind: "switch",
        nodeId: midiId,
        paramId: 0,
        height: 0,
        collapsed: false,
        colour: PALETTE[8],
        clips: [
          clip("Intro", PALETTE[8], 0, 16, "input", 2),
          clip("Verse", PALETTE[5], 16, 24, "input", 1),
          clip("Chorus", PALETTE[2], 48, 32, "input", 2),
          clip("", PALETTE[2], 88, 24, "input", 1),
        ],
      },
      {
        kind: "switch",
        nodeId: audioId,
        paramId: 0,
        height: 0,
        collapsed: false,
        colour: PALETTE[8],
        clips: [clip("Pad A", PALETTE[7], 0, 48, "auto"), clip("Pad B", PALETTE[1], 48, 64, "input", 2)],
      },
    ],
    markers: [
      { id: id++, name: "Intro", colour: PALETTE[8], start: 0 },
      { id: id++, name: "Verse", colour: PALETTE[5], start: 16 },
      { id: id++, name: "Chorus", colour: PALETTE[2], start: 48 },
    ],
    songEnd: 112,
    loopEnabled: true,
    loopStart: 16,
    loopEnd: 80,
    nextId: id,
  };
  const set = await bridge.setArrangement(next);
  report({
    label: "setArrangement returns the normalized arrangement: 6 clips, 3 markers, 112 beats",
    pass:
      !!set?.ok &&
      set.arrangement.songEnd === 112 &&
      set.arrangement.markers.length === 3 &&
      set.arrangement.lanes.reduce((n, l) => n + l.clips.length, 0) === 6,
    detail: `ok=${set?.ok}, songEnd=${set?.arrangement.songEnd}, markers=${set?.arrangement.markers.length}`,
  });

  const arrXml = await bridge.dumpProjectXml();
  report({
    label: "the arrangement reaches the project ValueTree",
    pass: arrXml.includes("<Arrangement") && arrXml.includes("<Clip") && arrXml.includes("<Marker"),
    detail: `Arrangement=${arrXml.includes("<Arrangement")}, Clip=${arrXml.includes("<Clip")}, Marker=${arrXml.includes("<Marker")}`,
  });

  await bridge.undo();
  const undone = await bridge.getArrangement();
  await bridge.redo();
  const redone = await bridge.getArrangement();
  report({
    label: "one undo removes the whole arrangement edit, redo restores it",
    pass: undone?.arrangement.markers.length === 0 && undone.arrangement.songEnd === 32 && redone?.arrangement.markers.length === 3,
    detail: `after undo markers=${undone?.arrangement.markers.length}, after redo markers=${redone?.arrangement.markers.length}`,
  });

  const seekOk = await bridge.seekTransport(20);
  const resumeOk = await bridge.resumeArrangementLane(midiId);
  report({
    label: "seekTransport and resumeArrangementLane round-trip",
    pass: seekOk === true && resumeOk === true,
    detail: `seek=${seekOk}, resume=${resumeOk}`,
  });
  // Back to beat 0: with an audio device the seek above really moves the
  // playhead, and runArrangementSelectionSelfTest pastes at the playhead,
  // expecting beat 0.
  await bridge.seekTransport(0);

  // Automation lanes: a knob's lane through setParamInArrangement, then a
  // drawn curve (a bent ramp and a dip) through setArrangement.
  const gainId = (await bridge.addNode("gain", 950, 80, 0)).newNodeId;
  await bridge.renameNode(gainId, "Lead");
  const gainNode = (await bridge.getGraphState()).nodes.find((n) => n.id === gainId);
  const gainParam = gainNode?.params.find((p) => !p.stepped);
  const autoAdded = gainParam ? await bridge.setParamInArrangement(gainId, gainParam.id, true) : null;
  const autoLane = autoAdded?.arrangement.lanes.find((l) => l.kind === "automation");
  report({
    label: "setParamInArrangement adds an automation lane with one flat clip over the song",
    pass:
      !!autoAdded?.ok &&
      !!autoLane &&
      autoLane.nodeId === gainId &&
      autoLane.clips.length === 1 &&
      autoLane.clips[0].length === autoAdded.arrangement.songEnd &&
      autoLane.clips[0].points.length === 2,
    detail: `ok=${autoAdded?.ok}, clips=${autoLane?.clips.length}, points=${autoLane?.clips[0]?.points.length}`,
  });

  if (autoAdded && autoLane) {
    const base = autoAdded.arrangement;
    const drawn: Arrangement = {
      ...base,
      lanes: base.lanes.map((l) =>
        l !== autoLane
          ? l
          : {
              ...l,
              clips: [
                {
                  ...l.clips[0],
                  name: "Build",
                  colour: PALETTE[0],
                  start: 16,
                  length: 32,
                  points: [
                    { offset: 0, value: 0.2, tension: 0.6 },
                    { offset: 24, value: 0.9, tension: 0 },
                    { offset: 32, value: 0.9, tension: 0 },
                  ],
                },
                {
                  ...l.clips[0],
                  id: base.nextId,
                  name: "",
                  colour: PALETTE[4],
                  start: 64,
                  length: 24,
                  points: [
                    { offset: 0, value: 0.8, tension: -0.5 },
                    { offset: 12, value: 0.3, tension: 0.5 },
                    { offset: 24, value: 0.8, tension: 0 },
                  ],
                },
              ],
            }
      ),
      nextId: base.nextId + 1,
    };
    const drawnResult = await bridge.setArrangement(drawn);
    const drawnLane = drawnResult?.arrangement.lanes.find((l) => l.kind === "automation");
    const pointXml = await bridge.dumpProjectXml();
    report({
      label: "an automation curve survives normalization and reaches the project ValueTree",
      pass:
        !!drawnResult?.ok &&
        drawnLane?.clips.length === 2 &&
        Math.abs(drawnLane.clips[0].points[0].tension - 0.6) < 1e-4 &&
        pointXml.includes("<Point") &&
        pointXml.includes('laneKind="1"'),
      detail: `ok=${drawnResult?.ok}, clips=${drawnLane?.clips.length}, Point=${pointXml.includes("<Point")}`,
    });
  }

  // Audio Loop lanes: the node's own tracks shown in the panel, no clips on
  // the lane itself, the lane persisted as laneKind 2.
  const songLoopId = (await bridge.addNode("audioLoop", 950, 320, 0)).newNodeId;
  await bridge.renameNode(songLoopId, "Stems");
  await bridge.addAudioLoopTrack(songLoopId);
  const stem = (startBeat: number, lengthBeats: number) => ({
    samplePath: "C:\\loom-selftest-missing.wav",
    startBeat,
    lengthBeats,
    sourceOffsetSeconds: 0,
    stretchMode: 0,
    stretchBpm: 0,
    reversed: false,
    pitchSemitones: 0,
    gainDb: 0,
    fadeInBeats: 1,
    fadeInCurve: 0,
    fadeOutBeats: 2,
    fadeOutCurve: 0,
    muted: false,
  });
  await bridge.setAudioLoopTracks(
    songLoopId,
    [
      { clips: [stem(0, 16), stem(32, 24)], muted: false, soloed: false },
      { clips: [stem(16, 40)], muted: false, soloed: false },
    ],
    16
  );
  const loopLaneResult = await bridge.setNodeInArrangement(songLoopId, true);
  const loopLane = loopLaneResult?.arrangement.lanes.find((l) => l.kind === "audioLoop");
  const loopXml = await bridge.dumpProjectXml();
  report({
    label: "setNodeInArrangement gives an Audio Loop a clip-less audioLoop lane, saved as laneKind 2",
    pass: !!loopLaneResult?.ok && loopLane?.nodeId === songLoopId && loopLane.clips.length === 0 && loopXml.includes('laneKind="2"'),
    detail: `ok=${loopLaneResult?.ok}, lane=${loopLane?.nodeId}, clips=${loopLane?.clips.length}, laneKind2=${loopXml.includes('laneKind="2"')}`,
  });

  // Piano Roll lanes: the node's own notes shown and edited in the panel,
  // no clips on the lane, persisted as laneKind 3, the grid drawn.
  const songRollId = (await bridge.addNode("pianoroll", 950, 520, 0)).newNodeId;
  await bridge.setPianoRollNotes(
    songRollId,
    [
      { pitch: 60, startBeat: 0, lengthBeats: 1, velocity: 0.8 },
      { pitch: 64, startBeat: 20, lengthBeats: 2, velocity: 0.6 },
    ],
    8
  );
  const rollLaneResult = await bridge.setNodeInArrangement(songRollId, true);
  const rollLane = rollLaneResult?.arrangement.lanes.find((l) => l.kind === "pianoRoll");
  const rollXml = await bridge.dumpProjectXml();
  report({
    label: "setNodeInArrangement gives a Piano Roll a clip-less pianoRoll lane, saved as laneKind 3",
    pass: !!rollLaneResult?.ok && rollLane?.nodeId === songRollId && rollLane.clips.length === 0 && rollXml.includes('laneKind="3"'),
    detail: `ok=${rollLaneResult?.ok}, lane=${rollLane?.nodeId}, clips=${rollLane?.clips.length}, laneKind3=${rollXml.includes('laneKind="3"')}`,
  });

  await refresh();
  useGraphStore.getState().showDockTab("arrangement");
  await new Promise((resolve) => setTimeout(resolve, 300));
  const drawnNotes = document.querySelectorAll(".arrangement-panel .arrangement-piano-roll__note").length;
  report({
    label: "the Piano Roll lane draws the node's notes in the Arrangement panel",
    pass: drawnNotes === 2,
    detail: `notes drawn=${drawnNotes}`,
  });
  // The selection test below drives the panel by geometry: leave it the
  // lanes it was written against.
  await bridge.setNodeInArrangement(songRollId, false);
  await refresh();
  await runArrangementViewSelfTest(report);
  await runArrangementSelectionSelfTest(report, songLoopId);
}

// The dock reopens at its last height and the Arrangement at its last zoom,
// and AppSettings holds both for the next launch. Puts the user's own view back at the end.
async function runArrangementViewSelfTest(report: (r: StepResult) => void) {
  const store = useGraphStore.getState;
  const wait = (ms: number) => new Promise((resolve) => setTimeout(resolve, ms));
  const panelHeight = () => document.querySelector<HTMLElement>(".bottom-dock")?.offsetHeight ?? 0;
  const gridWidth = () => document.querySelector<HTMLElement>(".arrangement-panel .arrangement-timeline__grid")?.offsetWidth ?? 0;
  const original = { height: store().dockHeight, zoom: store().arrangementZoom };

  store().setDockHeight(300);
  store().setArrangementZoom(1);
  await wait(200);
  const widthAtOne = gridWidth();

  store().setArrangementZoom(2);
  await wait(500);
  const saved = await bridge.getArrangementView();
  store().toggleDockTab("arrangement");
  await wait(200);
  const closed = !document.querySelector(".arrangement-panel");
  store().toggleDockTab("arrangement");
  await wait(200);
  const height = panelHeight();
  const width = gridWidth();
  report({
    label: "the Arrangement panel reopens at its last height and zoom, and AppSettings saved both",
    pass: closed && height === 300 && widthAtOne > 0 && width === widthAtOne * 2 && saved.height === 300 && saved.zoom === 2,
    detail: `closed=${closed}, height=${height}, width=${widthAtOne}->${width}, saved=${saved.height}/${saved.zoom}`,
  });

  store().setDockHeight(original.height);
  store().setArrangementZoom(original.zoom);
  await wait(500);
}

// The panel-wide selection, through real pointer and key events on the real
// DOM: Ctrl+drag over every lane kind, the group move, delete and paste,
// Shift+click. Each edit is undone, so the run still ends on the full panel.
async function runArrangementSelectionSelfTest(report: (r: StepResult) => void, loopId: number) {
  const settle = () => new Promise((resolve) => setTimeout(resolve, 200));
  const store = useGraphStore.getState;
  await settle();

  const inner = document.querySelector<HTMLElement>(".arrangement-panel .arrangement-timeline__inner");
  const scroller = document.querySelector<HTMLElement>(".arrangement-panel .arrangement-timeline");
  if (!inner || !scroller) {
    report({ label: "the Arrangement panel is open for the selection test", pass: false, detail: "no timeline in the DOM" });
    return;
  }
  const fire = (target: EventTarget, type: string, x: number, y: number, mods: PointerEventInit = {}) =>
    target.dispatchEvent(new PointerEvent(type, { bubbles: true, cancelable: true, clientX: x, clientY: y, button: 0, ...mods }));
  const middle = (el: Element) => {
    const r = el.getBoundingClientRect();
    return { x: r.left + r.width / 2, y: r.top + r.height / 2 };
  };
  // Audio Loop clips are .arrangement-clip too: tell them apart by data attribute.
  const laneClips = () => inner.querySelectorAll("[data-arrangement-clip]");
  const audioClips = () => inner.querySelectorAll("[data-audio-clip]");
  const selectedLane = () => inner.querySelectorAll("[data-arrangement-clip].arrangement-clip--selected").length;
  const selectedAudio = () => inner.querySelectorAll("[data-audio-clip].arrangement-clip--selected").length;
  const clipStarts = () => store().arrangement.lanes.flatMap((l) => l.clips.map((c) => c.start));
  const audioStarts = () =>
    (store().nodes.find((n) => n.data.id === loopId)?.data.audioLoopTracks ?? []).flatMap((t) => t.clips.map((c) => c.startBeat));
  const undo = async () => {
    await store().undo();
    await settle();
  };
  const sameList = (a: number[], b: number[]) => a.length === b.length && a.every((v, i) => v === b[i]);

  // Ctrl+drag across the whole panel from the top-left lane.
  const selectAllByZone = async () => {
    const box = inner.getBoundingClientRect();
    const from = inner.querySelector(".arrangement-lane__cells");
    if (!from) return false;
    const corner = from.getBoundingClientRect();
    const start = { x: corner.left + 1, y: corner.top + 1 };
    fire(from, "pointerdown", start.x, start.y, { ctrlKey: true });
    fire(window, "pointermove", box.right, box.bottom, { ctrlKey: true });
    await settle();
    const drawn = inner.querySelector(".arrangement-timeline__marquee") !== null;
    fire(window, "pointerup", box.right, box.bottom, { ctrlKey: true });
    await settle();
    return drawn;
  };

  const grid = inner.querySelector<HTMLElement>(".arrangement-timeline__grid");
  const track = inner.querySelector<HTMLElement>(".audio-loop-editor__track-lane");
  report({
    label: "one time grid sits behind every lane, the Audio Loop tracks draw none of their own",
    pass: !!grid?.style.backgroundImage.includes("repeating-linear-gradient") && track?.style.backgroundImage === "",
    detail: `grid=${grid?.style.backgroundImage.length}, track=${track?.style.backgroundImage.length}`,
  });

  const totalLane = laneClips().length;
  const totalAudio = audioClips().length;
  const drawn = await selectAllByZone();
  report({
    label: "Ctrl+drag selects the clips of every lane kind, Audio Loop tracks included",
    pass: drawn && totalLane > 0 && totalAudio === 3 && selectedLane() === totalLane && selectedAudio() === totalAudio,
    detail: `marquee=${drawn}, lane ${selectedLane()}/${totalLane}, audio ${selectedAudio()}/${totalAudio}`,
  });

  // A plain drag on a selected clip moves the block 16 beats, at the
  // panel's 12px a beat times its zoom, which the user's view may have set.
  const sixteenBeatsPx = 16 * 12 * store().arrangementZoom;
  const lanes0 = clipStarts();
  const audio0 = audioStarts();
  const grabbed = laneClips()[0];
  const grab = middle(grabbed);
  fire(grabbed, "pointerdown", grab.x, grab.y);
  fire(window, "pointermove", grab.x + sixteenBeatsPx, grab.y);
  await settle();
  fire(window, "pointerup", grab.x + sixteenBeatsPx, grab.y);
  await settle();
  report({
    label: "dragging a selected clip moves lane and audio clips together by the same beats",
    pass: sameList(clipStarts(), lanes0.map((b) => b + 16)) && sameList(audioStarts(), audio0.map((b) => b + 16)),
    detail: `lanes ${lanes0.join(",")} -> ${clipStarts().join(",")}, audio ${audio0.join(",")} -> ${audioStarts().join(",")}`,
  });
  await undo();
  report({
    label: "one undo restores the whole group move",
    pass: sameList(clipStarts(), lanes0) && sameList(audioStarts(), audio0),
    detail: `lanes ${clipStarts().join(",")}, audio ${audioStarts().join(",")}`,
  });

  await selectAllByZone();
  scroller.focus();
  scroller.dispatchEvent(new KeyboardEvent("keydown", { key: "Delete", bubbles: true, cancelable: true }));
  await settle();
  const deleted = clipStarts().length + audioStarts().length;
  await undo();
  report({
    label: "Delete removes the whole selection, one undo brings it all back",
    pass: deleted === 0 && sameList(clipStarts(), lanes0) && sameList(audioStarts(), audio0),
    detail: `left after delete=${deleted}, after undo lanes=${clipStarts().length}, audio=${audioStarts().length}`,
  });

  await selectAllByZone();
  scroller.focus();
  // Ctrl+X then Ctrl+V: the paste lands at the playhead (beat 0 here, the
  // earliest clip's own start), so everything comes back where it was.
  // The arrangement test's seekTransport(20) puts it back at 0 itself; no
  // seek here, since without an audio device one would never apply.
  scroller.dispatchEvent(new KeyboardEvent("keydown", { key: "x", ctrlKey: true, bubbles: true, cancelable: true }));
  await settle();
  const cutLeft = clipStarts().length + audioStarts().length;
  scroller.dispatchEvent(new KeyboardEvent("keydown", { key: "v", ctrlKey: true, bubbles: true, cancelable: true }));
  await settle();
  const sorted = (list: number[]) => [...list].sort((x, y) => x - y);
  const pasted = { lanes: sorted(clipStarts()), audio: sorted(audioStarts()) };
  await undo();
  await undo();
  report({
    label: "Ctrl+X then Ctrl+V pastes the audio clips with the lane clips, one undo each",
    pass:
      cutLeft === 0 &&
      sameList(pasted.lanes, sorted(lanes0)) &&
      sameList(pasted.audio, sorted(audio0)) &&
      sameList(clipStarts(), lanes0) &&
      sameList(audioStarts(), audio0),
    detail: `left after cut=${cutLeft}, pasted lanes=${pasted.lanes.join(",")}, audio=${pasted.audio.join(",")}, after undo audio=${audioStarts().join(",")}`,
  });

  // Pasted onto the originals (playhead at 0), every copy overwrites its
  // original: audio clips now overwrite like the lane clips do.
  await selectAllByZone();
  scroller.focus();
  scroller.dispatchEvent(new KeyboardEvent("keydown", { key: "c", ctrlKey: true, bubbles: true, cancelable: true }));
  await settle();
  scroller.dispatchEvent(new KeyboardEvent("keydown", { key: "v", ctrlKey: true, bubbles: true, cancelable: true }));
  await settle();
  const overwritten = { lanes: clipStarts().length, audio: audioStarts().length };
  await undo();
  report({
    label: "a paste over the originals overwrites them, audio clips like lane clips",
    pass: overwritten.lanes === lanes0.length && overwritten.audio === audio0.length,
    detail: `lanes ${lanes0.length} -> ${overwritten.lanes}, audio ${audio0.length} -> ${overwritten.audio}`,
  });

  // A plain click clears it all, so what follows starts from nothing.
  const blank = inner.querySelector(".arrangement-markers");
  if (blank) {
    const at = middle(blank);
    fire(blank, "pointerdown", at.x, at.y);
    fire(window, "pointerup", at.x, at.y);
  }
  await settle();
  const cleared = selectedLane() + selectedAudio();

  for (const el of [laneClips()[0], audioClips()[0]]) {
    const at = middle(el);
    fire(el, "pointerdown", at.x, at.y, { ctrlKey: true });
    fire(window, "pointerup", at.x, at.y, { ctrlKey: true });
    await settle();
  }
  report({
    label: "Ctrl+click adds a clip of each kind to the selection",
    pass: cleared === 0 && selectedLane() === 1 && selectedAudio() === 1,
    detail: `after clear=${cleared}, lane=${selectedLane()}, audio=${selectedAudio()}`,
  });

  // Alt+click splits (Shift+click deletes, see a68d808's modifier convention).
  const laneCut = laneClips()[0];
  const cutAt = middle(laneCut);
  fire(laneCut, "pointerdown", cutAt.x, cutAt.y, { altKey: true });
  fire(window, "pointerup", cutAt.x, cutAt.y, { altKey: true });
  await settle();
  const laneAfter = clipStarts().length;
  const audioCut = audioClips()[0];
  const audioAt = middle(audioCut);
  fire(audioCut, "pointerdown", audioAt.x, audioAt.y, { altKey: true });
  fire(window, "pointerup", audioAt.x, audioAt.y, { altKey: true });
  await settle();
  const audioAfter = audioStarts().length;
  await undo();
  await undo();
  report({
    label: "Alt+click cuts a lane clip and an Audio Loop clip",
    pass: laneAfter === lanes0.length + 1 && audioAfter === audio0.length + 1 && sameList(clipStarts(), lanes0) && sameList(audioStarts(), audio0),
    detail: `lane ${lanes0.length} -> ${laneAfter}, audio ${audio0.length} -> ${audioAfter}`,
  });

  // The docked editor is a small Arrangement panel: the same ruler, grid,
  // labels and clips, its readouts in the dock header. Left open, so the run's screenshot shows it.
  store().openNodeEditor(loopId, "audioLoop");
  await settle();
  const docked = document.querySelector<HTMLElement>(".editor-panel .audio-loop-editor");
  const parts = {
    header: !!document.querySelector(".bottom-dock__meta .arrangement-panel__position"),
    ruler: !!docked?.querySelector(".arrangement-ruler .arrangement-ruler__tick"),
    grid: !!docked?.querySelector(".arrangement-timeline__grid"),
    end: !!docked?.querySelector(".arrangement-ruler__song-end"),
    clips: docked?.querySelectorAll("[data-audio-clip].arrangement-clip").length ?? 0,
    labels: docked?.querySelectorAll(".audio-loop-editor__track-label-row.arrangement-lane__label").length ?? 0,
  };
  report({
    label: "the docked Audio Loop editor draws the Arrangement's header, ruler, grid, End flag, labels and clips",
    pass: parts.header && parts.ruler && parts.grid && parts.end && parts.clips === audio0.length && parts.labels === 2,
    detail: JSON.stringify(parts),
  });
}

export function SelfTestPanel() {
  const [results, setResults] = useState<StepResult[]>([]);
  const [xml, setXml] = useState("");
  const [done, setDone] = useState(false);
  const refresh = useGraphStore((s) => s.refresh);

  useEffect(() => {
    let cancelled = false;
    void (async () => {
      const collected: StepResult[] = [];
      const finalXml = await runSelfTest((r) => {
        if (!cancelled) {
          collected.push(r);
          setResults([...collected]);
        }
      }, refresh);
      if (!cancelled) {
        setXml(finalXml);
        setDone(true);

        const passCount = collected.filter((r) => r.pass).length;
        const summary =
          passCount === collected.length
            ? `SELFTEST PASS ${passCount}/${collected.length}`
            : `SELFTEST FAIL ${passCount}/${collected.length}: ${collected
                .filter((r) => !r.pass)
                .map((r) => `${r.label} [${r.detail}]`)
                .join(" | ")}`;
        void bridge.logMessage(summary);
      }
    })();
    return () => {
      cancelled = true;
    };
    // Runs once on mount — self-test, not a reactive view.
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, []);

  const passCount = results.filter((r) => r.pass).length;
  const allPass = done && passCount === results.length;

  return (
    <div className="self-test-panel">
      <h2 className="self-test-panel__heading">
        Self-test {done ? (allPass ? "— all passed" : "— FAILURES") : "— running…"}
      </h2>
      <ul className="self-test-panel__list">
        {results.map((r, i) => (
          <li key={i} className={r.pass ? "self-test-panel__item--pass" : "self-test-panel__item--fail"}>
            {r.pass ? "✓" : "✗"} {r.label}
            <span className="self-test-panel__detail">({r.detail})</span>
          </li>
        ))}
      </ul>

      {done && (
        <>
          <h3 className="self-test-panel__subheading">ValueTree dump</h3>
          <pre className="self-test-panel__xml-dump">
            {xml}
          </pre>
        </>
      )}
    </div>
  );
}
