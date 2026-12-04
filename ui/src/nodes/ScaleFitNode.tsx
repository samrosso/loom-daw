/**
 * ScaleFit - MIDI note quantizer. Bespoke (not DeviceNode's generic path)
 * only because Scale = Custom needs a one-octave keyboard strip to edit its
 * note set; Root and Degrees still render through the shared ParamKnob, same
 * "compact node reusing ParamKnob/PortRow for the real controls" shape as
 * CurveLfoNode.tsx / LfoNode.tsx.
 *
 * Key and Chord are plain extra Midi-In ports (PortRow renders them): a held
 * Key note replaces Root, held Chord notes replace the whole scale. See
 * Source/Nodes/ScaleFitProcessor.h.
 *
 * The Custom note set is a 12-bit mask carried on an ordinary non-exposed
 * stepped param (CUSTOM_MASK_PARAM_ID) - see Source/Nodes/ScaleFitProcessor.h.
 * Editing a key is a plain param write (live preview + committed setParam),
 * so it persists and undo-tracks with no bespoke bridge call.
 */
import { memo } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { isBlackKey } from "@/nodes/pianoRollShared";
import { Select, type SelectOption } from "@/lib/Select";
import {
  CUSTOM_MASK_ALL_NOTES,
  CUSTOM_MASK_PARAM_ID,
  CUSTOM_SCALE_INDEX,
  DEGREES_PARAM_ID,
  ROOT_PARAM_ID,
  SCALE_INTERVALS,
  SCALE_LABELS,
  SCALE_PARAM_ID,
  SNAP_LABELS,
  SNAP_PARAM_ID,
  maskFromIntervals,
  noteInMask,
  noteNameForOffset,
  toggleBit,
} from "@/nodes/scaleFitShared";
import type { ParamDescriptor, PortDescriptor } from "@/types";

function portsByDirection(ports: PortDescriptor[], direction: "in" | "out") {
  return ports.filter((p) => p.direction === direction);
}

const SCALE_OPTIONS: SelectOption[] = SCALE_LABELS.map((label, value) => ({ value, label }));
const SNAP_OPTIONS: SelectOption[] = SNAP_LABELS.map((label, value) => ({ value, label }));

function KnobFor({ nodeId, param, canExposeToGroup }: { nodeId: number; param: ParamDescriptor; canExposeToGroup: boolean }) {
  return (
    <ParamKnob
      nodeId={nodeId}
      paramId={param.id}
      name={param.name}
      value={param.value}
      rangeStart={param.rangeStart}
      rangeEnd={param.rangeEnd}
      resetValue={param.resetValue}
      stepped={param.stepped}
      logarithmic={param.logarithmic}
      mappedControlPort={param.mappedControlPort}
      kind="scaleFit"
      exposedToGroup={param.exposedToGroup}
      canExposeToGroup={canExposeToGroup}
    />
  );
}

function ScaleFitNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const rootParam = byId(ROOT_PARAM_ID);
  const scaleParam = byId(SCALE_PARAM_ID);
  const maskParam = byId(CUSTOM_MASK_PARAM_ID);
  const snapParam = byId(SNAP_PARAM_ID);
  const degreesParam = byId(DEGREES_PARAM_ID);
  const canExposeToGroup = data.parentGroupId !== 0;

  const root = Math.round(rootParam?.value ?? 0);
  const scaleIndex = Math.round(scaleParam?.value ?? 0);
  const mask = Math.round(maskParam?.value ?? CUSTOM_MASK_ALL_NOTES);
  const isCustom = scaleIndex === CUSTOM_SCALE_INDEX;

  // Both calls mirror DeviceNode's commitStep: the live call patches the
  // store (syncState() does not refetch params) and previews audio, the
  // committed call is the undo-tracked write.
  const writeParam = async (paramId: number, value: number) => {
    setParamValueLive(nodeId, paramId, value);
    await setParamValue(nodeId, paramId, value);
  };

  const onScaleChange = async (next: number) => {
    // Switching INTO Custom from a fixed scale seeds the mask with that
    // scale's notes, so the user tweaks from a musical starting point
    // rather than a blank/chromatic strip. Only here, in the change
    // handler - never in an effect on the value - so project load / undo /
    // redo never re-seed a saved mask. A first undo reverts the Scale (the
    // visible change); the seeded mask is inert until Custom is chosen again.
    if (next === CUSTOM_SCALE_INDEX && scaleIndex !== CUSTOM_SCALE_INDEX) {
      const intervals = SCALE_INTERVALS[scaleIndex];
      const seeded = intervals ? maskFromIntervals(intervals) : CUSTOM_MASK_ALL_NOTES;
      await writeParam(CUSTOM_MASK_PARAM_ID, seeded);
    }
    await writeParam(SCALE_PARAM_ID, next);
  };

  return (
    <div className={`scale-fit-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="scale-fit-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Scale Fit" />
      </div>

      <div className="scale-fit-node__ports node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="scale-fit-node__params node-box__params">
        {rootParam && <KnobFor nodeId={nodeId} param={rootParam} canExposeToGroup={canExposeToGroup} />}

        <ParamCell name="Scale" span={2}>
          <Select options={SCALE_OPTIONS} value={scaleIndex} onChange={(v) => void onScaleChange(v)} />
        </ParamCell>

        {snapParam && (
          <ParamCell name="Snap" span={2}>
            <Select
              options={SNAP_OPTIONS}
              value={Math.round(snapParam.value)}
              onChange={(v) => void writeParam(SNAP_PARAM_ID, v)}
            />
          </ParamCell>
        )}

        {degreesParam && <KnobFor nodeId={nodeId} param={degreesParam} canExposeToGroup={canExposeToGroup} />}

        {isCustom && (
          <div className="scale-fit-node__keys nodrag" role="group" aria-label="Custom scale notes">
            {Array.from({ length: 12 }, (_, offset) => {
              const inScale = noteInMask(mask, offset);
              const black = isBlackKey((root + offset) % 12);
              const isRoot = offset === 0;
              const label = noteNameForOffset(root, offset);
              return (
                <button
                  key={offset}
                  type="button"
                  className={[
                    "scale-fit-node__key",
                    black ? "scale-fit-node__key--black" : "scale-fit-node__key--white",
                    inScale ? "scale-fit-node__key--in" : "",
                    isRoot ? "scale-fit-node__key--root" : "",
                  ]
                    .filter(Boolean)
                    .join(" ")}
                  title={isRoot ? `${label} (root)` : label}
                  aria-pressed={inScale}
                  onClick={() => void writeParam(CUSTOM_MASK_PARAM_ID, toggleBit(mask, offset))}
                >
                  {label}
                </button>
              );
            })}
          </div>
        )}
      </div>
    </div>
  );
}

export const ScaleFitNode = memo(ScaleFitNodeImpl);
