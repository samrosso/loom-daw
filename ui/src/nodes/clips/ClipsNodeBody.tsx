/**
 * The body shared by the MIDI Clips and Audio Clips nodes (NodeKind::
 * MidiSwitch / AudioSwitch; AudioSwitchNode.tsx and MidiSwitchNode.tsx are
 * thin wrappers). One input list of launch slots, a Mode chip row, and the
 * Sequence / Random / Trigger editors.
 *
 * State language, the same on every row (no pulsing, see the record
 * controls): a filled accent triangle plays, an outlined one plays next.
 * When the moment of the switch is known (a queued pick landing on
 * Quantize, the next Sequence step), the row's bottom border fills up until
 * it lands, driven from the transport's ppqPosition outside React.
 *
 * Sequence mode is anchored at bar 1 (clipsSequence.ts), so the step
 * highlight and playhead are exact. A manual pick there puts the node
 * "live" (the backend's isSequenceLive); the section's Live chip queues
 * SWITCH_RESUME_PORT_ID to follow the sequence again.
 */
import { memo, useEffect, useRef, useState } from "react";
import { Handle, Position, type NodeProps } from "@xyflow/react";
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { ArrangementBadge } from "@/arrangement/ArrangementBadge";
import { useGraphStore, type LoomNode } from "@/store";
import { liveStore } from "@/live/liveStore";
import { useLiveFrame, useLiveSelector, useLiveValue } from "@/live/useLive";
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { PORT_COLORS } from "@/lib/portColors";
import { ADD_ROW_BUTTON_CLASS, chipButtonClass } from "@/lib/buttonStyles";
import { useIsOverview } from "@/OverviewContext";
import { LengthField } from "@/lib/length/LengthField";
import { SIXTEENTH_BEATS } from "@/lib/length/lengthUnits";
import {
  DEFAULT_STEP_BEATS,
  MAX_INPUTS,
  MIN_INPUTS,
  MODE_MANUAL,
  MODE_RANDOM,
  MODE_SEQUENCE,
  MODE_TRIGGER,
  SWITCH_RESUME_PORT_ID,
  SWITCH_STOP_PORT_ID,
  midiInputPorts,
  rotationForExistingInputs as midiRotation,
  triggerInPort as midiTriggerPort,
  weightsForExistingInputs as midiWeights,
} from "@/nodes/midiSwitchShared";
import {
  audioInputPorts,
  modInputPorts,
  rotationForExistingInputs as audioRotation,
  triggerInPort as audioTriggerPort,
  weightsForExistingInputs as audioWeights,
} from "@/nodes/audioSwitchShared";
import { SwitchInputRenameField } from "@/nodes/SwitchInputRenameField";
import { formatBbs, playedSteps, sequenceAt, snapStepBeats, totalBeats, MIN_STEP_BEATS } from "@/nodes/clips/clipsSequence";
import type { MidiSwitchInputWeight, MidiSwitchRotationStep, ParamDescriptor, PortDescriptor } from "@/types";

export type ClipsKind = "audio" | "midi" | "mod";

// Source/Nodes/*SwitchProcessor.h: modeParamId, gridDivisionParamId (the
// Quantize length in beats) and AudioSwitch's fadeMsParamId.
const MODE_PARAM_ID = 1;
const QUANTIZE_PARAM_ID = 2;
const FADE_PARAM_ID = 3;
const QUANTIZE_MAX_BEATS = 64;

const MODES = [
  { value: MODE_MANUAL, label: "Manual", title: "Click a clip to play it on the next Quantize boundary" },
  { value: MODE_SEQUENCE, label: "Sequence", title: "Play the step list on the song timeline, from bar 1" },
  { value: MODE_RANDOM, label: "Random", title: "Pick a clip at random on every Quantize boundary" },
  { value: MODE_TRIGGER, label: "Trigger", title: "Each note on Trigger In moves one step" },
] as const;

const KINDS = {
  audio: {
    title: "Audio Clips",
    article: "An Audio Clips",
    channel: "audioSwitchState",
    paramKind: "audioSwitch",
    portKind: "audio",
    fadeName: "Fade",
    inputs: audioInputPorts,
    triggerPort: audioTriggerPort,
    rotation: audioRotation,
    weights: audioWeights,
  },
  // Audio Clips' engine and bridge calls over Control ins/out, see
  // GraphTypes.h's NodeKind::ModSwitch. Fade is named Glide here.
  mod: {
    title: "Mod Clips",
    article: "A Mod Clips",
    channel: "audioSwitchState",
    paramKind: "modSwitch",
    portKind: "control",
    fadeName: "Glide",
    inputs: modInputPorts,
    triggerPort: audioTriggerPort,
    rotation: audioRotation,
    weights: audioWeights,
  },
  midi: {
    title: "MIDI Clips",
    article: "A MIDI Clips",
    channel: "midiSwitchState",
    paramKind: "midiSwitch",
    portKind: "midi",
    fadeName: "Fade",
    inputs: midiInputPorts,
    triggerPort: midiTriggerPort,
    rotation: midiRotation,
    weights: midiWeights,
  },
} as const;

type Upcoming = { port: number; timing: "quantize" | "step" | "none" };

function useClipsActions(kind: ClipsKind) {
  // Mod Clips shares Audio Clips' bridge calls (same engine).
  // Mod Clips shares Audio Clips' bridge calls (same engine).
  const audio = kind !== "midi";
  return {
    queue: useGraphStore((s) => (audio ? s.queueAudioSwitchInput : s.queueMidiSwitchInput)),
    add: useGraphStore((s) => (audio ? s.addAudioSwitchInput : s.addMidiSwitchInput)),
    remove: useGraphStore((s) => (audio ? s.removeAudioSwitchInput : s.removeMidiSwitchInput)),
    setState: useGraphStore((s) => (audio ? s.setAudioSwitchState : s.setMidiSwitchState)),
  };
}

function PlayGlyph({ state }: { state: "on" | "next" | "idle" }) {
  return (
    <svg className={`clips-node__glyph clips-node__glyph--${state}`} width="8" height="9" viewBox="0 0 8 9" aria-hidden="true">
      <path d="M1 1.2 7 4.5 1 7.8Z" />
    </svg>
  );
}

// Shift+hover previews deleting the wire into this input, like PortRow.
function useShiftDeletePreview(nodeId: number, portId: number) {
  const setPendingDeleteEdge = useGraphStore((s) => s.setPendingDeleteEdge);
  const [hovering, setHovering] = useState(false);
  const edgeIntoPort = () =>
    useGraphStore.getState().edges.find((e) => e.target === String(nodeId) && e.targetHandle === String(portId));

  useEffect(() => {
    if (!hovering) return;
    function onKeyChange(e: KeyboardEvent) {
      if (e.key !== "Shift") return;
      if (e.type !== "keydown") {
        setPendingDeleteEdge(null);
        return;
      }
      const edge = edgeIntoPort();
      setPendingDeleteEdge(edge ? Number(edge.id) : null);
    }
    window.addEventListener("keydown", onKeyChange);
    window.addEventListener("keyup", onKeyChange);
    return () => {
      window.removeEventListener("keydown", onKeyChange);
      window.removeEventListener("keyup", onKeyChange);
    };
  });

  return {
    onPointerEnter: (e: React.PointerEvent) => {
      setHovering(true);
      if (!e.shiftKey) return;
      const edge = edgeIntoPort();
      if (edge) setPendingDeleteEdge(Number(edge.id));
    },
    onPointerLeave: () => {
      setHovering(false);
      setPendingDeleteEdge(null);
    },
  };
}

function useMidiLearn(nodeId: number, portId: number) {
  const midiLearnState = useGraphStore((s) => s.midiLearnState);
  const start = useGraphStore((s) => s.startMidiLearnForSwitchInput);
  const cancel = useGraphStore((s) => s.cancelMidiLearn);
  const learning =
    midiLearnState.active &&
    midiLearnState.targetKind === "switchInput" &&
    midiLearnState.targetNodeId === nodeId &&
    midiLearnState.targetPortId === portId;
  const mapped = useGraphStore((s) =>
    s.midiMappings.some((m) => m.targetKind === "switchInput" && m.targetNodeId === nodeId && m.targetPortId === portId),
  );
  return { learning, mapped, toggle: () => void (learning ? cancel() : start(nodeId, portId)) };
}

// Random mode's chance bar: drag sideways, 0 to 4.
function WeightBar({ weight, share, onChange, onCommit }: {
  weight: number;
  share: number;
  onChange: (w: number) => void;
  onCommit: () => void;
}) {
  const dragging = useRef(false);
  // Up and cancel both commit, so a cancelled drag never leaves a live-only weight.
  const endDrag = (e: React.PointerEvent<HTMLSpanElement>) => {
    if (!dragging.current) return;
    dragging.current = false;
    if (e.currentTarget.hasPointerCapture(e.pointerId)) e.currentTarget.releasePointerCapture(e.pointerId);
    onCommit();
  };
  const fromPointer = (e: React.PointerEvent<HTMLSpanElement>) => {
    const r = e.currentTarget.getBoundingClientRect();
    onChange(Math.round(Math.min(4, Math.max(0, ((e.clientX - r.left) / Math.max(1, r.width)) * 4)) * 20) / 20);
  };
  return (
    <>
      <span
        className="nodrag clips-node__weight"
        title={`Weight ${weight.toFixed(2)}. Drag to change the chance`}
        onClick={(e) => e.stopPropagation()}
        onPointerDown={(e) => {
          if (e.button !== 0) return;
          e.stopPropagation();
          e.currentTarget.setPointerCapture(e.pointerId);
          dragging.current = true;
          fromPointer(e);
        }}
        onPointerMove={(e) => dragging.current && fromPointer(e)}
        onPointerUp={endDrag}
        onPointerCancel={endDrag}
      >
        <span className="clips-node__weight-fill" style={{ width: `${(weight / 4) * 100}%` }} />
      </span>
      <span className="clips-node__pct">{Math.round(share * 100)}%</span>
    </>
  );
}

function InputRow({
  kind,
  nodeId,
  port,
  index,
  state,
  upcoming,
  canRemove,
  weight,
}: {
  kind: ClipsKind;
  nodeId: number;
  port: PortDescriptor;
  index: number;
  state: "on" | "next" | "idle";
  upcoming: Upcoming | null;
  canRemove: boolean;
  weight?: { value: number; share: number; onChange: (w: number) => void; onCommit: () => void };
}) {
  const isOverview = useIsOverview();
  const { queue, remove } = useClipsActions(kind);
  const [renaming, setRenaming] = useState(false);
  const hover = useShiftDeletePreview(nodeId, port.id);
  const learn = useMidiLearn(nodeId, port.id);
  const timed = state === "next" && upcoming !== null && upcoming.timing !== "none";
  const tag = state !== "next" || upcoming === null ? null : upcoming.timing === "step" ? "next" : "queued";
  const title =
    state === "on"
      ? `${port.name} is playing`
      : state === "next"
        ? `${port.name} plays next. Click again to cancel`
        : `Click to play ${port.name} on the next Quantize boundary`;

  return (
    <RadixContextMenu.Root>
      <RadixContextMenu.Trigger asChild>
        <div
          {...hover}
          className={`nodrag clips-node__row clips-node__row--${state}${timed ? " clips-node__row--count" : ""}`}
          onClick={(e) => {
            // A click on the port handle starts a wire, not a pick.
            if (renaming || (e.target as HTMLElement).closest(".react-flow__handle")) return;
            void queue(nodeId, port.id);
          }}
          title={title}
        >
          {!isOverview && (
            <Handle
              id={String(port.id)}
              type="target"
              position={Position.Left}
              data-port-kind={KINDS[kind].portKind}
              className="clips-node__handle port-handle"
              style={{ "--port-color": PORT_COLORS[KINDS[kind].portKind] } as React.CSSProperties}
            />
          )}
          <span className="clips-node__num">{index + 1}</span>
          <PlayGlyph state={state} />
          {renaming ? (
            <SwitchInputRenameField
              nodeId={nodeId}
              portId={port.id}
              name={port.name}
              className="clips-node__rename"
              onDone={() => setRenaming(false)}
            />
          ) : (
            <span className="truncate-fill clips-node__name">{port.name}</span>
          )}
          {tag && <span className="clips-node__tag">{tag}</span>}
          {weight && <WeightBar weight={weight.value} share={weight.share} onChange={weight.onChange} onCommit={weight.onCommit} />}
          {learn.learning && <span className="midi-learn-dot" title="Listening for MIDI…" />}
          {!learn.learning && learn.mapped && <span className="clips-node__mapped" title="Mapped to a MIDI controller" />}
          {!isOverview && (
            <button
              type="button"
              className="nodrag clips-node__remove"
              disabled={!canRemove}
              onClick={(e) => {
                e.stopPropagation();
                void remove(nodeId, port.id);
              }}
              title={canRemove ? "Remove this input" : `${KINDS[kind].article} node keeps at least ${MIN_INPUTS} input`}
            >
              ×
            </button>
          )}
        </div>
      </RadixContextMenu.Trigger>
      <RadixContextMenu.Portal>
        <RadixContextMenu.Content className="clips-node__menu popup-surface popup-menu" onCloseAutoFocus={(e) => e.preventDefault()}>
          <RadixContextMenu.Item onSelect={() => setRenaming(true)} className="popup-surface__item">
            Rename
          </RadixContextMenu.Item>
          <RadixContextMenu.Item onSelect={learn.toggle} className="popup-surface__item">
            {learn.learning ? "Cancel MIDI Learn" : "MIDI Learn"}
          </RadixContextMenu.Item>
          {!isOverview && (
            <RadixContextMenu.Item
              disabled={!canRemove}
              onSelect={() => void remove(nodeId, port.id)}
              className="popup-surface__item"
            >
              Remove
            </RadixContextMenu.Item>
          )}
        </RadixContextMenu.Content>
      </RadixContextMenu.Portal>
    </RadixContextMenu.Root>
  );
}

function StopRow({ kind, nodeId, stopped, queued }: { kind: ClipsKind; nodeId: number; stopped: boolean; queued: boolean }) {
  const { queue } = useClipsActions(kind);
  const learn = useMidiLearn(nodeId, SWITCH_STOP_PORT_ID);
  const state = stopped ? "stopped" : queued ? "next" : "idle";
  return (
    <RadixContextMenu.Root>
      <RadixContextMenu.Trigger asChild>
        <div
          className={`nodrag clips-node__row clips-node__row--stop clips-node__row--${state}${queued ? " clips-node__row--count" : ""}`}
          onClick={() => void queue(nodeId, SWITCH_STOP_PORT_ID)}
          title={
            stopped
              ? "Stopped. Click a clip to start again"
              : queued
                ? "Stops on the next Quantize boundary"
                : "Stop every clip on the next Quantize boundary"
          }
        >
          <span className="clips-node__num" />
          <span className="clips-node__stop-glyph" aria-hidden="true" />
          <span className="truncate-fill clips-node__name">Stop</span>
          {queued && <span className="clips-node__tag">queued</span>}
          {learn.learning && <span className="midi-learn-dot" title="Listening for MIDI…" />}
          {!learn.learning && learn.mapped && <span className="clips-node__mapped" title="Mapped to a MIDI controller" />}
        </div>
      </RadixContextMenu.Trigger>
      <RadixContextMenu.Portal>
        <RadixContextMenu.Content className="clips-node__menu popup-surface popup-menu" onCloseAutoFocus={(e) => e.preventDefault()}>
          <RadixContextMenu.Item onSelect={learn.toggle} className="popup-surface__item">
            {learn.learning ? "Cancel MIDI Learn" : "MIDI Learn"}
          </RadixContextMenu.Item>
        </RadixContextMenu.Content>
      </RadixContextMenu.Portal>
    </RadixContextMenu.Root>
  );
}

function ModeChips({ nodeId, param }: { nodeId: number; param: ParamDescriptor }) {
  const [local, setLocal] = useState<number | null>(null);
  const value = local ?? Math.round(param.value);
  const choose = async (v: number) => {
    if (v === value) return;
    setLocal(v);
    const graph = useGraphStore.getState();
    graph.setParamValueLive(nodeId, param.id, v);
    await graph.setParamValue(nodeId, param.id, v);
    setLocal(null);
  };
  return (
    <div className="param-chips clips-node__modes" role="radiogroup" aria-label="Mode">
      {MODES.map((m) => (
        <button
          key={m.value}
          type="button"
          role="radio"
          aria-checked={value === m.value}
          title={m.title}
          onClick={() => void choose(m.value)}
          className={chipButtonClass(value === m.value ? "selected" : "neutral")}
        >
          {m.label}
        </button>
      ))}
    </div>
  );
}

// Sequence: a strip of steps at their real proportions, the playhead, and
// an editor for the picked step.
function SequenceEditor({
  inputs,
  steps,
  playingIndex,
  live,
  resumeQueued,
  playheadRef,
  onChange,
  onCommit,
  onResume,
}: {
  inputs: PortDescriptor[];
  steps: MidiSwitchRotationStep[];
  playingIndex: number;
  live: boolean;
  resumeQueued: boolean;
  playheadRef: React.RefObject<HTMLDivElement | null>;
  onChange: (steps: MidiSwitchRotationStep[]) => void;
  onCommit: (steps: MidiSwitchRotationStep[]) => void;
  onResume: () => void;
}) {
  const [picked, setPicked] = useState(0);
  const stripRef = useRef<HTMLDivElement>(null);
  const drag = useRef<{ index: number; x0: number; beats0: number; pxPerBeat: number; steps: MidiSwitchRotationStep[] } | null>(null);
  const pickedIndex = Math.min(picked, steps.length - 1);
  const step = steps[pickedIndex];
  const numberOf = (portId: number) => inputs.findIndex((p) => p.id === portId) + 1;
  const nameOf = (portId: number) => inputs.find((p) => p.id === portId)?.name ?? "?";

  const update = (index: number, patch: Partial<MidiSwitchRotationStep>) =>
    steps.map((s, i) => (i === index ? { ...s, ...patch } : s));

  // Up and cancel both commit, so a cancelled resize never leaves draft steps behind.
  const endResize = (e: React.PointerEvent<HTMLSpanElement>) => {
    const d = drag.current;
    if (!d) return;
    drag.current = null;
    if (e.currentTarget.hasPointerCapture(e.pointerId)) e.currentTarget.releasePointerCapture(e.pointerId);
    onCommit(d.steps);
  };

  return (
    <div className="clips-node__section">
      <div className="clips-node__section-head">
        <span>Sequence</span>
        <span className="clips-node__total" title="Loop length, from bar 1">
          {formatBbs(totalBeats(steps))}
        </span>
        <button
          type="button"
          disabled={!live && !resumeQueued}
          onClick={onResume}
          className={`${chipButtonClass(live || resumeQueued ? "selected" : "neutral", "clips-node__live")}${resumeQueued ? " clips-node__live--count" : ""}`}
          title={
            resumeQueued
              ? "Follows the sequence again on the next Quantize boundary"
              : live
                ? "Live: a clip you picked plays instead of the sequence. Click to follow the sequence again"
                : "Click a clip to play it live, off the sequence"
          }
        >
          Live
        </button>
      </div>

      {steps.length === 0 ? (
        <span className="clips-node__hint">Add a step. Until then each input plays for one Quantize length.</span>
      ) : (
        <div className={`clips-node__strip${live ? " clips-node__strip--live" : ""}`} ref={stripRef}>
          {steps.map((s, i) => (
            <button
              key={i}
              type="button"
              className={`nodrag clips-node__block${i === playingIndex && !live ? " clips-node__block--on" : ""}${i === pickedIndex ? " clips-node__block--picked" : ""}`}
              style={{ flexGrow: s.lengthBeats }}
              onClick={() => setPicked(i)}
              title={`Step ${i + 1}: ${nameOf(s.inputPort)}, ${formatBbs(s.lengthBeats)}`}
            >
              <span className="clips-node__block-num">{numberOf(s.inputPort)}</span>
              <span className="clips-node__block-name">{nameOf(s.inputPort)}</span>
              <span
                className="nodrag clips-node__resize"
                title="Drag to change the length. Hold Shift for sixteenths"
                onClick={(e) => e.stopPropagation()}
                onPointerDown={(e) => {
                  if (e.button !== 0) return;
                  e.stopPropagation();
                  const width = stripRef.current?.getBoundingClientRect().width ?? 1;
                  e.currentTarget.setPointerCapture(e.pointerId);
                  setPicked(i);
                  drag.current = { index: i, x0: e.clientX, beats0: s.lengthBeats, pxPerBeat: width / totalBeats(steps), steps };
                }}
                onPointerMove={(e) => {
                  const d = drag.current;
                  if (!d) return;
                  const snap = e.shiftKey ? SIXTEENTH_BEATS : 1;
                  const raw = d.beats0 + (e.clientX - d.x0) / d.pxPerBeat;
                  const beats = Math.max(MIN_STEP_BEATS, snapStepBeats(Math.round(raw / snap) * snap));
                  d.steps = d.steps.map((st, k) => (k === d.index ? { ...st, lengthBeats: beats } : st));
                  onChange(d.steps);
                }}
                onPointerUp={endResize}
                onPointerCancel={endResize}
              />
            </button>
          ))}
          <div className="clips-node__playhead" ref={playheadRef} />
        </div>
      )}

      <div className="clips-node__step-tools">
        {step && (
          <>
            <span className="clips-node__step-label">Step {pickedIndex + 1}</span>
            <div className="clips-node__input-chips">
              {inputs.map((p, k) => (
                <button
                  key={p.id}
                  type="button"
                  title={p.name}
                  onClick={() => onCommit(update(pickedIndex, { inputPort: p.id }))}
                  className={chipButtonClass(p.id === step.inputPort ? "selected" : "neutral", "clips-node__input-chip")}
                >
                  {k + 1}
                </button>
              ))}
            </div>
            <button
              type="button"
              className="nodrag clips-node__remove clips-node__remove--shown"
              disabled={steps.length <= 1}
              onClick={() => {
                onCommit(steps.filter((_, i) => i !== pickedIndex));
                setPicked(Math.max(0, pickedIndex - 1));
              }}
              title="Remove this step"
            >
              ×
            </button>
            <span className="clips-node__step-label">Length</span>
            <LengthField
              className="clips-node__step-length"
              beats={step.lengthBeats}
              min={MIN_STEP_BEATS}
              onChange={(beats) => onChange(update(pickedIndex, { lengthBeats: snapStepBeats(beats) }))}
              onCommit={(beats) => onCommit(update(pickedIndex, { lengthBeats: snapStepBeats(beats) }))}
            />
          </>
        )}
        <button
          type="button"
          className={`${ADD_ROW_BUTTON_CLASS} clips-node__add-step`}
          disabled={steps.length >= 32}
          onClick={() => {
            const fresh = { inputPort: step?.inputPort ?? inputs[0]?.id ?? 1, lengthBeats: DEFAULT_STEP_BEATS };
            onCommit([...steps, fresh]);
            setPicked(steps.length);
          }}
        >
          + Step
        </button>
      </div>
    </div>
  );
}

// Trigger: the same step list as a chain; each Trigger In note moves one link.
function TriggerEditor({
  inputs,
  steps,
  triggerPort,
  onCommit,
}: {
  inputs: PortDescriptor[];
  steps: MidiSwitchRotationStep[];
  triggerPort?: PortDescriptor;
  onCommit: (steps: MidiSwitchRotationStep[]) => void;
}) {
  const numberOf = (portId: number) => inputs.findIndex((p) => p.id === portId) + 1;
  const nameOf = (portId: number) => inputs.find((p) => p.id === portId)?.name ?? "?";
  const nextInput = (portId: number) => {
    const k = inputs.findIndex((p) => p.id === portId);
    return inputs[(k + 1) % inputs.length]?.id ?? portId;
  };
  return (
    <div className="clips-node__section">
      {triggerPort && (
        <div className="clips-node__trigger">
          <PortRow port={triggerPort} id={String(triggerPort.id)} />
        </div>
      )}
      <div className="clips-node__chain">
        {steps.map((s, i) => (
          <span key={i} className="clips-node__chain-item">
            {i > 0 && <span className="clips-node__arrow">›</span>}
            <button
              type="button"
              className="nodrag clips-node__link"
              title="Click to change the input"
              onClick={() => onCommit(steps.map((st, k) => (k === i ? { ...st, inputPort: nextInput(st.inputPort) } : st)))}
            >
              <span className="clips-node__block-num">{numberOf(s.inputPort)}</span>
              {nameOf(s.inputPort)}
              {steps.length > 1 && (
                <span
                  className="clips-node__link-remove"
                  title="Remove this step"
                  onClick={(e) => {
                    e.stopPropagation();
                    onCommit(steps.filter((_, k) => k !== i));
                  }}
                >
                  ×
                </span>
              )}
            </button>
          </span>
        ))}
        <button
          type="button"
          className={`${ADD_ROW_BUTTON_CLASS} clips-node__add-link`}
          disabled={steps.length >= 32}
          onClick={() => onCommit([...steps, { inputPort: inputs[0]?.id ?? 1, lengthBeats: DEFAULT_STEP_BEATS }])}
          title="Add a step"
        >
          +
        </button>
      </div>
      <span className="clips-node__hint">Each note on Trigger In moves one step, on the next Quantize boundary.</span>
    </div>
  );
}

function ClipsNodeBodyImpl({ kind, id, data, selected }: NodeProps<LoomNode> & { kind: ClipsKind }) {
  const cfg = KINDS[kind];
  const isOverview = useIsOverview();
  const nodeId = Number(id);
  const actions = useClipsActions(kind);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);
  const setParamValue = useGraphStore((s) => s.setParamValue);

  const inputs = cfg.inputs(data.ports);
  const outputs = data.ports.filter((p) => p.direction === "out");
  const triggerPort = cfg.triggerPort(data.ports);
  const byId = (paramId: number) => data.params.find((p) => p.id === paramId);
  const modeParam = byId(MODE_PARAM_ID);
  const quantizeParam = byId(QUANTIZE_PARAM_ID);
  const fadeParam = kind !== "midi" ? byId(FADE_PARAM_ID) : undefined;
  const mode = Math.round(modeParam?.value ?? MODE_MANUAL);
  const quantizeBeats = quantizeParam?.value ?? 4;

  const savedRotation = cfg.rotation(data.rotation ?? [], data.ports);
  const savedWeights = cfg.weights(data.weights ?? [], data.ports);
  // Edits in flight (a dragged step edge, a dragged weight) show before the
  // backend round trip; cleared once committed.
  const [draftSteps, setDraftSteps] = useState<MidiSwitchRotationStep[] | null>(null);
  const [draftWeights, setDraftWeights] = useState<MidiSwitchInputWeight[] | null>(null);
  const rotation = draftSteps ?? savedRotation;
  const weights = draftWeights ?? savedWeights;
  const steps = playedSteps(rotation, inputs.map((p) => p.id), quantizeBeats);

  const liveState = useLiveValue(cfg.channel as "audioSwitchState", nodeId);
  const active = liveState?.activeInput ?? 0;
  const pending = liveState?.pendingInput ?? 0;
  const live = mode === MODE_SEQUENCE && (liveState?.live ?? false);

  // Re-render only when the playing step changes, not on every tick.
  const playingIndex = useLiveSelector("transport", "ppqPosition", (ppq) =>
    mode === MODE_SEQUENCE ? (sequenceAt(steps, ppq ?? 0)?.index ?? -1) : -1,
  );

  let upcoming: Upcoming | null = null;
  if (pending !== 0) upcoming = { port: pending, timing: "quantize" };
  else if (mode === MODE_SEQUENCE && !live && active !== 0 && playingIndex >= 0 && steps.length > 1) {
    const next = steps[(playingIndex + 1) % steps.length].inputPort;
    if (next !== active) upcoming = { port: next, timing: "step" };
  }

  // The countdown and the playhead, written straight to the DOM.
  const rootRef = useRef<HTMLDivElement>(null);
  const playheadRef = useRef<HTMLDivElement>(null);
  useLiveFrame([{ channel: "transport", key: "ppqPosition" }], () => {
    const ppq = liveStore.get("transport", "ppqPosition") ?? 0;
    let p = 0;
    if (upcoming?.timing === "quantize" && quantizeBeats > 0) p = (((ppq % quantizeBeats) + quantizeBeats) % quantizeBeats) / quantizeBeats;
    if (upcoming?.timing === "step") {
      const c = sequenceAt(steps, ppq);
      if (c) p = (ppq - c.start) / Math.max(1e-9, c.end - c.start);
    }
    rootRef.current?.style.setProperty("--clips-p", p.toFixed(4));

    const head = playheadRef.current;
    const total = totalBeats(rotation);
    if (head && total > 0) {
      const pos = (((ppq % total) + total) % total) / total;
      head.style.setProperty("--clips-head", pos.toFixed(5));
    }
  });

  function commitSteps(next: MidiSwitchRotationStep[]) {
    setDraftSteps(next);
    void actions.setState(nodeId, mode, 1, 1, next, weights).finally(() => setDraftSteps(null));
  }
  function commitWeights(next: MidiSwitchInputWeight[]) {
    void actions.setState(nodeId, mode, 1, 1, rotation, next).finally(() => setDraftWeights(null));
  }

  const weightSum = weights.reduce((sum, w) => sum + w.weight, 0) || 1;
  const canRemove = inputs.length > MIN_INPUTS;

  return (
    <div ref={rootRef} className={`clips-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="clips-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback={cfg.title} />
        <ArrangementBadge nodeId={nodeId} />
        <span className="clips-node__count">
          {inputs.length}/{MAX_INPUTS}
        </span>
      </div>

      <div className="clips-node__controls node-box__params">
        {modeParam && <ModeChips nodeId={nodeId} param={modeParam} />}
        {fadeParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={fadeParam.id}
            name={cfg.fadeName}
            value={fadeParam.value}
            rangeStart={fadeParam.rangeStart}
            rangeEnd={fadeParam.rangeEnd}
            resetValue={fadeParam.resetValue}
            stepped={fadeParam.stepped}
            logarithmic={fadeParam.logarithmic}
            mappedControlPort={fadeParam.mappedControlPort}
            kind={cfg.paramKind}
            canExposeToGroup={data.parentGroupId !== 0}
            exposedToGroup={fadeParam.exposedToGroup}
          />
        )}
        {quantizeParam && (
          <ParamCell name="Quantize" span={fadeParam ? 2 : "full"}>
            <LengthField
              beats={quantizeParam.value}
              onChange={(beats) => setParamValueLive(nodeId, quantizeParam.id, beats)}
              onCommit={(beats) => void setParamValue(nodeId, quantizeParam.id, beats)}
              min={SIXTEENTH_BEATS}
              max={QUANTIZE_MAX_BEATS}
            />
          </ParamCell>
        )}
      </div>

      <div className="clips-node__list">
        {inputs.map((port, i) => {
          const state = active === port.id ? "on" : upcoming?.port === port.id ? "next" : "idle";
          const w = weights.find((x) => x.inputPort === port.id);
          return (
            <InputRow
              key={port.id}
              kind={kind}
              nodeId={nodeId}
              port={port}
              index={i}
              state={state}
              upcoming={upcoming}
              canRemove={canRemove}
              weight={
                mode === MODE_RANDOM && w
                  ? {
                      value: w.weight,
                      share: w.weight / weightSum,
                      onChange: (value) => setDraftWeights(weights.map((x) => (x.inputPort === port.id ? { ...x, weight: value } : x))),
                      onCommit: () => commitWeights(draftWeights ?? weights),
                    }
                  : undefined
              }
            />
          );
        })}
        <StopRow kind={kind} nodeId={nodeId} stopped={active === 0} queued={active !== 0 && pending === SWITCH_STOP_PORT_ID} />
        {!isOverview && (
          <button
            type="button"
            onClick={() => void actions.add(nodeId)}
            disabled={inputs.length >= MAX_INPUTS}
            className={`${ADD_ROW_BUTTON_CLASS} clips-node__add`}
            title={inputs.length >= MAX_INPUTS ? `${cfg.article} node holds at most ${MAX_INPUTS} inputs` : "Add another input"}
          >
            + Input{inputs.length >= MAX_INPUTS ? ` (${MAX_INPUTS} max)` : ""}
          </button>
        )}
      </div>

      {mode === MODE_SEQUENCE && (
        <SequenceEditor
          inputs={inputs}
          steps={rotation}
          playingIndex={rotation.length > 0 ? playingIndex : -1}
          live={live}
          resumeQueued={pending === SWITCH_RESUME_PORT_ID}
          playheadRef={playheadRef}
          onChange={setDraftSteps}
          onCommit={commitSteps}
          onResume={() => void actions.queue(nodeId, SWITCH_RESUME_PORT_ID)}
        />
      )}

      {mode === MODE_TRIGGER ? (
        <TriggerEditor inputs={inputs} steps={rotation} triggerPort={triggerPort} onCommit={commitSteps} />
      ) : (
        triggerPort && (
          <div className="clips-node__trigger clips-node__trigger--dim" title="Used in Trigger mode">
            <PortRow port={triggerPort} id={String(triggerPort.id)} />
          </div>
        )
      )}

      <div className="clips-node__outputs">
        {outputs.map((p) => (
          <PortRow key={p.id} port={p} id={String(p.id)} />
        ))}
      </div>
    </div>
  );
}

export const ClipsNodeBody = memo(ClipsNodeBodyImpl);
