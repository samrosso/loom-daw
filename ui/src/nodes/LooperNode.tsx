/**
 * The Looper node: one stereo loop with overdub and undo. Bespoke rather
 * than DeviceNode because its four transport actions are buttons, not
 * knobs, and its state (recording, overdubbing, loop length, play head)
 * is a live readout.
 *
 * Param ids are Source/Nodes/LooperProcessor.h's own constexpr ids,
 * hand-synced (AGENTS.md's ui/src/types.ts gotcha). The action params
 * (Record, Play/Stop, Undo, Clear) are presses: a button writes 1 through
 * previewParam and the backend releases it straight to 0, so there is no
 * undo step and the param never rests at 1. Every button and the Mode
 * chips offer MIDI Learn on right-click, through the shared MidiLearnMenu.
 * Length is a beat count (0 for Auto) on the shared Bars.Beat.16th
 * LengthField, whose right-click is its own Set Value menu. It stays live
 * on a playing Sync loop, which then plays that many beats of its take.
 *
 * Only the transport state bits are React state (useLiveSelector). The
 * length readout and the play head move every tick and are painted on the
 * live overlay.
 */
import { memo, useLayoutEffect, useRef, type CSSProperties } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import * as bridge from "@/bridge";
import { liveStore, type LooperLiveState } from "@/live/liveStore";
import { useLiveSelector } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { LiveText } from "@/live/overlay/LiveText";
import { tokenColor } from "@/live/overlay/slotStyle";
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { MidiLearnMenu } from "@/nodes/MidiLearnMenu";
import { formatBarsBeat16, formatSeconds } from "@/lib/format";
import { LengthField } from "@/lib/length/LengthField";
import { SIXTEENTH_BEATS } from "@/lib/length/lengthUnits";
import { chipButtonClass } from "@/lib/buttonStyles";
import { RecordArmButton, type RecordArmState } from "@/lib/RecordArmButton";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const MODE_PARAM_ID = 1;
const LENGTH_PARAM_ID = 2;
const LEVEL_PARAM_ID = 3;
const FEEDBACK_PARAM_ID = 4;
const THRU_PARAM_ID = 5;
const RECORD_ACTION_ID = 10;
const PLAY_ACTION_ID = 11;
const UNDO_ACTION_ID = 12;
const CLEAR_ACTION_ID = 13;

const MODE_LABELS = ["Free", "Sync"] as const;
// LooperProcessor::maxLengthBeats. Length is in beats, 0 is Auto.
const MAX_LENGTH_BEATS = 64;
// What turning Auto off picks before any fixed length was set: one bar.
const DEFAULT_FIXED_BEATS = 4;

// LooperProcessor::State.
const STATE_EMPTY = 0;
const STATE_WAITING = 1;
const STATE_RECORDING = 2;
const STATE_PLAYING = 3;
const STATE_OVERDUBBING = 4;
const STATE_STOPPED = 5;

const STATE_LABELS = [
  "Empty",
  "Waiting for bar",
  "Recording",
  "Playing",
  "Overdubbing",
  "Stopped",
];

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

// Sync lengths read in Bars.Beat.16th, like the Length field; Free ones in
// seconds. A fixed-length take in progress shows its target too.
function formatLength(s: LooperLiveState | undefined): string {
  if (!s) return "";
  if (s.state === STATE_RECORDING) {
    if (!s.synced) return formatSeconds(s.lengthSeconds);
    const sofar = formatBarsBeat16(s.lengthBeats);
    return s.targetBeats > 0
      ? `${sofar}/${formatBarsBeat16(s.targetBeats)}`
      : sofar;
  }
  if (s.lengthSeconds <= 0) return "";
  if (s.synced && s.lengthBeats > 0) return formatBarsBeat16(s.lengthBeats);
  return formatSeconds(s.lengthSeconds);
}

function stateLabel(
  state: number,
  synced: boolean,
  transportPlaying: boolean,
): string {
  if (state === STATE_WAITING && !transportPlaying) return "Waiting for Play";
  if (
    synced &&
    !transportPlaying &&
    (state === STATE_PLAYING || state === STATE_OVERDUBBING)
  )
    return "Paused with transport";
  return STATE_LABELS[state] ?? "";
}

function press(nodeId: number, paramId: number) {
  void bridge.previewParam(nodeId, paramId, 1);
}

function recordButtonState(
  state: number,
  stopPending: boolean,
): RecordArmState {
  if (state === STATE_WAITING || stopPending) return "waiting";
  if (state === STATE_RECORDING || state === STATE_OVERDUBBING)
    return "recording";
  return "idle";
}

function recordButtonLabel(state: number, stopPending: boolean): string {
  if (stopPending) return "Ending";
  switch (state) {
    case STATE_WAITING:
      return "Waiting";
    case STATE_RECORDING:
      return "Recording";
    case STATE_OVERDUBBING:
      return "Overdub";
    case STATE_PLAYING:
    case STATE_STOPPED:
      return "Overdub";
    default:
      return "Record";
  }
}

function recordButtonTitle(state: number): string {
  switch (state) {
    case STATE_EMPTY:
      return "Record a new loop (Sync waits for the next bar)";
    case STATE_WAITING:
      return "Waiting for the next bar - click to cancel";
    case STATE_RECORDING:
      return "Finish the take and play it";
    case STATE_OVERDUBBING:
      return "Stop overdubbing, keep playing";
    default:
      return "Overdub a new layer";
  }
}

// The loop's play head, painted on the live overlay.
function PositionBar({
  nodeId,
  hasLoop,
}: {
  nodeId: number;
  hasLoop: boolean;
}) {
  const ref = useRef<HTMLDivElement>(null);
  const last = useRef(-1);
  const { remeasure, invalidate } = useLiveSlot({
    kind: "looper.position",
    sources: [{ channel: "looperStates", key: nodeId }],
    parts: () => [ref.current],
    draw(ctx, [part]) {
      const s = liveStore.get("looperStates", nodeId);
      // A fixed-length Sync take shows its progress; a loop shows its play head.
      const recording = s?.state === STATE_RECORDING;
      const position = !s
        ? -1
        : recording
          ? s.targetBeats > 0
            ? s.position
            : -1
          : s.lengthSeconds > 0
            ? s.position
            : -1;
      last.current = position;
      if (position < 0 || part.w <= 0) return;
      const playing =
        s?.state === STATE_PLAYING || s?.state === STATE_OVERDUBBING;
      const red = recording || s?.state === STATE_OVERDUBBING;
      ctx.fillStyle = tokenColor(
        red ? "red-400" : "cyan-400",
        playing || recording ? 0.55 : 0.25,
      );
      ctx.fillRect(
        part.x,
        part.y,
        Math.min(1, Math.max(0, position)) * part.w,
        part.h,
      );
    },
    debug: () => last.current,
  });
  useLayoutEffect(() => {
    remeasure();
    invalidate();
  }, [hasLoop, remeasure, invalidate]);

  return (
    <div ref={ref} className="looper-node__position node-box__visualizer" />
  );
}

// A stepped param as equal-width chips under its cell label; option i
// writes value i. Right-click offers MIDI Learn, like every param chip row.
function ChipChoice({
  nodeId,
  param,
  labels,
  title,
}: {
  nodeId: number;
  param: ParamDescriptor;
  labels: readonly string[];
  title: (label: string) => string;
}) {
  const choice = Math.round(param.value);
  const commit = (v: number) => {
    const graph = useGraphStore.getState();
    graph.setParamValueLive(nodeId, param.id, v);
    void graph.setParamValue(nodeId, param.id, v);
  };
  return (
    <ParamCell name={param.name} span="full">
      <MidiLearnMenu nodeId={nodeId} paramId={param.id} className="param-chips">
        {labels.map((label, i) => (
          <button
            key={label}
            type="button"
            title={title(label)}
            aria-pressed={choice === i}
            onClick={() => choice !== i && commit(i)}
            className={chipButtonClass(choice === i ? "selected" : "neutral")}
          >
            {label}
          </button>
        ))}
      </MidiLearnMenu>
    </ParamCell>
  );
}

// Sync Length: Auto, or a fixed Bars.Beat.16th length. Auto is 0 on the
// backend. It is live on a Sync loop: the loop plays that many beats of
// its take, and Auto plays the whole take. While Auto is on, the field
// shows the take's length when there is a Sync loop, else the last fixed
// length: turning Auto off picks it, and dragging the field picks a fixed
// length straight away.
function LengthChoice({
  nodeId,
  param,
}: {
  nodeId: number;
  param: ParamDescriptor;
}) {
  const auto = param.value <= 0;
  const lastFixed = useRef(auto ? DEFAULT_FIXED_BEATS : param.value);
  if (!auto) lastFixed.current = param.value;
  // With Auto on, a Sync loop's published length is its whole take.
  const takeBeats = useLiveSelector("looperStates", nodeId, (s) =>
    s && s.synced && s.state !== STATE_RECORDING && s.lengthSeconds > 0
      ? Math.round(s.lengthBeats / SIXTEENTH_BEATS) * SIXTEENTH_BEATS
      : 0,
  );
  const autoBeats = takeBeats > 0 ? takeBeats : lastFixed.current;

  const live = (beats: number) =>
    useGraphStore.getState().setParamValueLive(nodeId, param.id, beats);
  const commit = (beats: number) => {
    live(beats);
    void useGraphStore.getState().setParamValue(nodeId, param.id, beats);
  };

  return (
    <ParamCell name={param.name} span="full">
      <div className="looper-node__length-row param-chips">
        <button
          type="button"
          title={
            auto
              ? "Auto: the take ends on the bar after the second press, and the loop plays all of it. Click for a fixed length"
              : "End the take on the bar after the second press, and play all of it"
          }
          aria-pressed={auto}
          onClick={() => commit(auto ? autoBeats : 0)}
          className={chipButtonClass(auto ? "selected" : "neutral")}
        >
          Auto
        </button>
        <LengthField
          className={auto ? "looper-node__length-field--auto" : undefined}
          beats={auto ? autoBeats : param.value}
          onChange={live}
          onCommit={commit}
          min={SIXTEENTH_BEATS}
          max={MAX_LENGTH_BEATS}
        />
      </div>
    </ParamCell>
  );
}

function knob(
  nodeId: number,
  p: ParamDescriptor | undefined,
  canExposeToGroup: boolean,
) {
  if (!p) return null;
  return (
    <ParamKnob
      nodeId={nodeId}
      paramId={p.id}
      name={p.name}
      value={p.value}
      rangeStart={p.rangeStart}
      rangeEnd={p.rangeEnd}
      resetValue={p.resetValue}
      stepped={p.stepped}
      logarithmic={p.logarithmic}
      mappedControlPort={p.mappedControlPort}
      kind="looper"
      exposedToGroup={p.exposedToGroup}
      canExposeToGroup={canExposeToGroup}
    />
  );
}

function LooperNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");

  // State plus its flags packed into one number, so a tick that changes
  // none of them renders nothing.
  const bits = useLiveSelector(
    "looperStates",
    nodeId,
    (s) =>
      (s?.state ?? 0) |
      (s?.canUndo ? 8 : 0) |
      (s?.canRedo ? 16 : 0) |
      (s?.stopPending ? 32 : 0) |
      ((s?.lengthSeconds ?? 0) > 0 ? 64 : 0) |
      (s?.synced ? 128 : 0),
  );
  const state = bits & 7;
  const canUndo = (bits & 8) !== 0;
  const canRedo = (bits & 16) !== 0;
  const stopPending = (bits & 32) !== 0;
  const hasLoop = (bits & 64) !== 0 && state !== STATE_RECORDING;
  const synced = (bits & 128) !== 0;
  const active = state === STATE_RECORDING || state === STATE_OVERDUBBING;
  const playing = state === STATE_PLAYING || state === STATE_OVERDUBBING;
  const transportPlaying = useGraphStore((s) => s.isPlaying);

  const byId = (paramId: number) => data.params.find((p) => p.id === paramId);
  const modeParam = byId(MODE_PARAM_ID);
  const lengthParam = byId(LENGTH_PARAM_ID);
  const sync = (modeParam?.value ?? 0) >= 0.5;
  const canExpose = data.parentGroupId !== 0;

  return (
    <div
      className={`looper-node node-box ${selected ? "node-box--selected" : active ? "looper-node--recording" : ""}`}
    >
      <div className="looper-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Looper" />
      </div>

      <div className="looper-node__ports node-box__ports">
        <div>
          {inputs.map((p) => (
            <PortRow key={p.id} port={p} id={String(p.id)} />
          ))}
        </div>
        <div>
          {outputs.map((p) => (
            <PortRow key={p.id} port={p} id={String(p.id)} />
          ))}
        </div>
      </div>

      <div className="looper-node__transport rec-arm-row">
        <MidiLearnMenu
          nodeId={nodeId}
          paramId={RECORD_ACTION_ID}
          className="looper-node__action"
        >
          <RecordArmButton
            state={recordButtonState(state, stopPending)}
            title={recordButtonTitle(state)}
            onClick={() => press(nodeId, RECORD_ACTION_ID)}
          >
            {recordButtonLabel(state, stopPending)}
          </RecordArmButton>
        </MidiLearnMenu>

        <div className="looper-node__actions param-chips">
          <MidiLearnMenu
            nodeId={nodeId}
            paramId={PLAY_ACTION_ID}
            className="looper-node__action"
          >
            <button
              type="button"
              title={
                state === STATE_WAITING
                  ? "Cancel the waiting take"
                  : state === STATE_RECORDING
                    ? "Finish the take without playing it"
                    : playing
                      ? "Stop the loop"
                      : "Play the loop"
              }
              disabled={state === STATE_EMPTY}
              onClick={() => press(nodeId, PLAY_ACTION_ID)}
              className={chipButtonClass(playing ? "selected" : "neutral")}
            >
              {state === STATE_WAITING
                ? "Cancel"
                : playing || state === STATE_RECORDING
                  ? "Stop"
                  : "Play"}
            </button>
          </MidiLearnMenu>

          <MidiLearnMenu
            nodeId={nodeId}
            paramId={UNDO_ACTION_ID}
            className="looper-node__action"
          >
            <button
              type="button"
              title={
                canRedo ? "Bring the last layer back" : "Undo the last layer"
              }
              disabled={
                !canUndo &&
                !canRedo &&
                state !== STATE_RECORDING &&
                state !== STATE_WAITING
              }
              onClick={() => press(nodeId, UNDO_ACTION_ID)}
              className={chipButtonClass("neutral")}
            >
              {canRedo ? "Redo" : "Undo"}
            </button>
          </MidiLearnMenu>

          <MidiLearnMenu
            nodeId={nodeId}
            paramId={CLEAR_ACTION_ID}
            className="looper-node__action"
          >
            <button
              type="button"
              title="Clear the loop"
              disabled={state === STATE_EMPTY}
              onClick={() => press(nodeId, CLEAR_ACTION_ID)}
              className={chipButtonClass("danger")}
            >
              Clear
            </button>
          </MidiLearnMenu>
        </div>
      </div>

      <div
        className="looper-node__body node-box__params"
        style={{ "--param-cols": 3 } as CSSProperties}
      >
        <div className="looper-node__status">
          <PositionBar nodeId={nodeId} hasLoop={hasLoop} />
          <div className="looper-node__status-text">
            <span className="looper-node__state">
              {stateLabel(state, synced, transportPlaying)}
            </span>
            <LiveText
              className="looper-node__length"
              kind="looper.length"
              sources={[{ channel: "looperStates", key: nodeId }]}
              text={() => formatLength(liveStore.get("looperStates", nodeId))}
              widthEm={8}
            />
          </div>
        </div>

        {modeParam && (
          <ChipChoice
            nodeId={nodeId}
            param={modeParam}
            labels={MODE_LABELS}
            title={(l) =>
              l === "Free"
                ? "Free: the take is as long as you hold it, independent of the transport (next take)"
                : "Sync: takes start on a bar line, last Length, and play locked to the song (next take). Length stays live while the loop plays"
            }
          />
        )}
        {lengthParam && (sync || (synced && hasLoop)) && (
          <LengthChoice nodeId={nodeId} param={lengthParam} />
        )}

        {knob(nodeId, byId(LEVEL_PARAM_ID), canExpose)}
        {knob(nodeId, byId(FEEDBACK_PARAM_ID), canExpose)}
        {knob(nodeId, byId(THRU_PARAM_ID), canExpose)}
      </div>
    </div>
  );
}

export const LooperNode = memo(LooperNodeImpl);
