/**
 * Chord node on the tabbed shell.
 * The side column follows chordStates: name, notes out,
 * keys and the slot strip. Both strips paint on the overlay.
 */
import { memo, useEffect, useRef, useState, type ReactNode } from "react";
import type { NodeProps } from "@xyflow/react";
import * as bridge from "@/bridge";
import * as Menu from "@/lib/ContextMenu";
import { useGraphStore, isParamAutomated, type LoomNode } from "@/store";
import { NodeTitle, ParamCell, ParamKnob, PortRow, type CellSpan } from "@/nodes/DeviceNode";
import { useNodeTab, useTabMarks } from "@/nodes/NodeTabs";
import { TabStrip } from "@/lib/TabStrip";
import { ParamSwitch } from "@/nodes/ParamChips";
import { ChipRadios, chipGroupClass } from "@/lib/ChoiceChips";
import { Select } from "@/lib/Select";
import { DraftLengthField } from "@/lib/length/LengthField";
import { chipButtonClass } from "@/lib/buttonStyles";
import { commitParam } from "@/lib/params/commitParam";
import { formatPitch } from "@/lib/format";
import { liveStore } from "@/live/liveStore";
import { useLiveSelector, useLiveValue } from "@/live/useLive";
import { useLiveSlot } from "@/live/overlay/LiveOverlayReact";
import { insideBorder, textStyleOf, tokenColor } from "@/live/overlay/slotStyle";
import { PORT_COLORS } from "@/lib/portColors";
import { portsByDirection } from "@/lib/ports";
import {
  ADVANCE,
  DEFAULT_LEARN_MASK,
  LEARN_MAIN,
  LEARN_OFF,
  MODE,
  NUM_SLOTS,
  PARAM,
  REGISTER,
  SLOT_CHORD_LEARNED,
  chordName,
  clockOrder,
  deadReason,
  degreeLabels,
  learnIntervalName,
  readSettings,
  slotLabel,
  slotParamId,
  type ChordSettings,
  type SlotField,
} from "@/nodes/chordShared";
import type { ChordLiveState, ParamDescriptor } from "@/types";

type TabId = "chord" | "prog" | "slot" | "voicing" | "play";

const KEY_LOW = 36;
const KEY_HIGH = 83;
const BLACK_KEYS = new Set([1, 3, 6, 8, 10]);
const DEFAULT_INPUT = 48;
const SLOT_GAP = 2;
const CLOCK_BAR = 2;
const ALTER_LABELS = ["bb", "b", "Nat", "#", "x"];

const isBlack = (p: number) => BLACK_KEYS.has(((p % 12) + 12) % 12);
const pitchesOf = (s: ChordLiveState | undefined) => {
  const out: number[] = [];
  if (s) for (let i = 0; i < s.notes.length; i += 3) out.push(s.notes[i]);
  return out;
};

// The rarely changing part of chordStates.
interface ChordView {
  input: number;
  root: number;
  slot: number;
  rest: boolean;
  held: boolean;
  keyRoot: number;
  learn: number;
  pitches: string;
  clockSlot: number;
}
const viewOf = (s: ChordLiveState | undefined): ChordView => ({
  input: s?.input ?? -1,
  root: s?.root ?? -1,
  slot: s?.slot ?? -1,
  clockSlot: s?.clockSlot ?? -1,
  rest: s?.rest ?? false,
  held: s?.held ?? false,
  keyRoot: s?.keyRoot ?? -1,
  learn: s?.learn ?? LEARN_OFF,
  pitches: pitchesOf(s).join(","),
});
const sameView = (a: ChordView, b: ChordView) =>
  a.input === b.input &&
  a.root === b.root &&
  a.slot === b.slot &&
  a.clockSlot === b.clockSlot &&
  a.rest === b.rest &&
  a.held === b.held &&
  a.keyRoot === b.keyRoot &&
  a.learn === b.learn &&
  a.pitches === b.pitches;

// A choice param. Quantized ones with a Control In become knobs.
function Choice({
  nodeId,
  param,
  span = 1,
  chips = false,
  name,
  labels,
  canExposeToGroup,
}: {
  nodeId: number;
  param: ParamDescriptor | undefined;
  span?: CellSpan;
  chips?: boolean;
  name?: string;
  labels?: readonly string[];
  canExposeToGroup: boolean;
}) {
  const paramId = param?.id ?? -1;
  const isAutomated = useGraphStore((s) => isParamAutomated(s, nodeId, paramId, true));
  const learning = useGraphStore(
    (s) => s.midiLearnState.active && s.midiLearnState.targetNodeId === nodeId && s.midiLearnState.targetParamId === paramId
  );
  const live = useLiveValue("modulatedValues", isAutomated ? `${nodeId}:${paramId}` : undefined);
  if (!param) return null;
  if (param.quantized && param.mappedControlPort !== undefined) return <Knob nodeId={nodeId} param={param} canExposeToGroup={canExposeToGroup} />;

  const options = (labels ?? param.options ?? []).map((label, value) => ({ value, label }));
  const index = Math.round(live ?? param.value) - param.rangeStart;
  const commit = (i: number) => void commitParam(nodeId, param.id, i + param.rangeStart);
  const graph = useGraphStore.getState;
  return (
    <Menu.Root>
      <Menu.Trigger asChild>
        <ParamCell name={name ?? param.name} span={span}>
          {chips ? (
            <div className={chipGroupClass("segment-fill")} role="radiogroup" aria-label={param.name}>
              <ChipRadios options={options} value={index} onChange={commit} />
            </div>
          ) : (
            <Select options={options} value={index} onChange={commit} />
          )}
          {learning && <span className="midi-learn-dot" title="Listening for MIDI…" />}
        </ParamCell>
      </Menu.Trigger>
      <Menu.Content>
        <Menu.Item onSelect={() => void (learning ? graph().cancelMidiLearn() : graph().startMidiLearn(nodeId, param.id))}>
          {learning ? "Cancel MIDI Learn" : "MIDI Learn"}
        </Menu.Item>
        {param.quantized && (
          <Menu.Item onSelect={() => void graph().setControlTarget(nodeId, param.id, true)}>Add modulation input</Menu.Item>
        )}
        <Menu.Item onSelect={() => void graph().setParamInArrangement(nodeId, param.id, !isAutomated)}>
          {isAutomated ? "Remove from Arrangement" : "Add to Arrangement"}
        </Menu.Item>
      </Menu.Content>
    </Menu.Root>
  );
}

function Knob({ nodeId, param, canExposeToGroup }: { nodeId: number; param: ParamDescriptor | undefined; canExposeToGroup: boolean }) {
  if (!param) return null;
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
      quantized={param.quantized}
      logarithmic={param.logarithmic}
      mappedControlPort={param.mappedControlPort}
      kind="chord"
      exposedToGroup={param.exposedToGroup}
      canExposeToGroup={canExposeToGroup}
    />
  );
}

// Dims a control that cannot sound. It stays editable.
function Dead({ reason, children }: { reason: string | undefined; children: ReactNode }) {
  if (!reason) return children;
  return (
    <div className="param-dead" title={reason}>
      {children}
    </div>
  );
}

function LearnButton({ armed, onClick, title }: { armed: boolean; onClick: () => void; title: string }) {
  return (
    <ParamCell name="Capture" title={title}>
      <button type="button" className={chipButtonClass(armed ? "selected" : "neutral")} onClick={onClick}>
        {armed ? "Listening" : "Learn"}
      </button>
    </ParamCell>
  );
}

// Two octaves of interval keys, bit i above the lowest.
function MaskKeys({ mask, onToggle }: { mask: number; onToggle: (bit: number) => void }) {
  const row = (from: number) => (
    <div className="scale-fit-node__keys nodrag" role="group" aria-label={from === 0 ? "First octave" : "Second octave"}>
      {Array.from({ length: 12 }, (_, j) => {
        const bit = from + j;
        const on = ((mask >> bit) & 1) !== 0;
        return (
          <button
            key={bit}
            type="button"
            className={[
              "scale-fit-node__key",
              isBlack(j) ? "scale-fit-node__key--black" : "scale-fit-node__key--white",
              on ? "scale-fit-node__key--in" : "",
              bit === 0 ? "scale-fit-node__key--root" : "",
            ]
              .filter(Boolean)
              .join(" ")}
            aria-pressed={on}
            title={learnIntervalName(bit)}
            onClick={() => onToggle(bit)}
          >
            {learnIntervalName(bit)}
          </button>
        );
      })}
    </div>
  );
  return (
    <div className="chord-node__mask">
      {row(0)}
      {row(12)}
    </div>
  );
}

// Notes out in pitch order. Height is velocity.
function NotesView({ nodeId }: { nodeId: number }) {
  const ref = useRef<HTMLDivElement>(null);
  const lastKey = useRef("");
  const keyOf = () => {
    const s = liveStore.get("chordStates", nodeId);
    return s ? `${s.notes.join(",")}|${s.held}|${s.rest}` : "";
  };
  useLiveSlot({
    kind: "chord.notes",
    sources: [{ channel: "chordStates", key: nodeId }],
    parts: () => [ref.current],
    shouldDraw: () => keyOf() !== lastKey.current,
    draw(ctx, [part]) {
      lastKey.current = keyOf();
      const box = insideBorder(part);
      if (box.w <= 0 || box.h <= 0 || part.el === null) return;
      const s = liveStore.get("chordStates", nodeId);
      ctx.fillStyle = tokenColor("neutral-50", 0.1);
      ctx.fillRect(box.x, Math.round(box.y + box.h / 2), box.w, 1);
      if (s?.rest) {
        const text = textStyleOf(part.el);
        ctx.font = text.font;
        ctx.textAlign = "center";
        ctx.textBaseline = "middle";
        ctx.fillStyle = tokenColor("neutral-500");
        ctx.fillText("Rest", box.x + box.w / 2, box.y + box.h / 2);
        return;
      }
      const n = s ? s.notes.length / 3 : 0;
      if (n === 0) return;
      const bw = Math.min(16, (box.w - 8) / n);
      const x0 = box.x + (box.w - bw * n) / 2;
      const top = box.y + 4;
      const span = box.h - 5;
      const ghost = !s!.held;
      for (let i = 0; i < n; i++) {
        const h = Math.max(2, (span * s!.notes[i * 3 + 1]) / 127);
        const x = x0 + i * bw;
        const w = Math.max(1, bw - 2);
        ctx.fillStyle = tokenColor("amber-400", ghost ? 0.2 : 0.5);
        ctx.fillRect(x, top + span - h, w, h);
        ctx.fillStyle = tokenColor("amber-300", ghost ? 0.5 : 1);
        ctx.fillRect(x, top + span - h, w, 1);
      }
    },
  });
  return <div ref={ref} className="nodrag node-box__visualizer chord-node__view" title="Notes out, low to high. Height is velocity." />;
}

function KeyStrip({ pitches, held, root }: { pitches: readonly number[]; held: boolean; root: number }) {
  const lit = new Set(pitches);
  const whites: number[] = [];
  for (let p = KEY_LOW; p <= KEY_HIGH; p++) if (!isBlack(p)) whites.push(p);
  const width = 100 / whites.length;
  const key = (p: number, black: boolean, left: number, w: number) => {
    const on = lit.has(p);
    const cls = [
      "drum-synth-node__key",
      black ? "drum-synth-node__key--black" : "drum-synth-node__key--white",
      on ? (held ? "chord-node__key--on" : "chord-node__key--ghost") : "",
      on && root >= 0 && (p - root) % 12 === 0 ? "drum-synth-node__key--root" : "",
    ]
      .filter(Boolean)
      .join(" ");
    return (
      <span
        key={p}
        className={cls}
        style={{ left: `${left}%`, width: black ? `${w}%` : `calc(${w}% - 1px)` }}
        title={formatPitch(p)}
      />
    );
  };
  return (
    <>
      <div className="drum-synth-node__keys chord-node__keys">
        {whites.map((p, i) => key(p, false, i * width, width))}
        {whites.flatMap((p, i) => (p < KEY_HIGH && isBlack(p + 1) ? [key(p + 1, true, (i + 1) * width - width * 0.3, width * 0.6)] : []))}
      </div>
      <div className="drum-synth-node__keys-label">
        <span>{formatPitch(KEY_LOW)}</span>
        <span>{formatPitch(KEY_HIGH)}</span>
      </div>
    </>
  );
}

// Eight slot cells. The lit one sounds; Clock fills a bar.
function SlotStrip({
  nodeId,
  settings,
  selected,
  input,
  keyRoot,
  onPick,
}: {
  nodeId: number;
  settings: ChordSettings;
  selected: number;
  input: number;
  keyRoot: number;
  onPick: (slot: number) => void;
}) {
  const ref = useRef<HTMLDivElement>(null);
  const labels = Array.from({ length: NUM_SLOTS }, (_, i) => slotLabel(settings, i, input, keyRoot));
  const propsKey = `${labels.map((l) => l.roman).join(",")}|${settings.prog}|${settings.length}|${selected}`;
  const lastKey = useRef("");
  const keyOf = () => {
    const s = liveStore.get("chordStates", nodeId);
    return `${propsKey}|${s?.slot}|${s?.clockSlot}|${s ? Math.round(s.clockFraction * 64) : 0}`;
  };
  const slot = useLiveSlot({
    kind: "chord.slots",
    sources: [{ channel: "chordStates", key: nodeId }],
    parts: () => [ref.current],
    shouldDraw: () => keyOf() !== lastKey.current,
    draw(ctx, [part]) {
      lastKey.current = keyOf();
      const box = insideBorder(part);
      if (box.w <= 0 || box.h <= 0 || part.el === null) return;
      const s = liveStore.get("chordStates", nodeId);
      const text = textStyleOf(part.el);
      ctx.font = text.font;
      ctx.textAlign = "center";
      ctx.textBaseline = "middle";
      const cw = (box.w - 6 - SLOT_GAP * (NUM_SLOTS - 1)) / NUM_SLOTS;
      const y = box.y + 3;
      const ch = box.h - 6;
      for (let i = 0; i < NUM_SLOTS; i++) {
        const x = box.x + 3 + i * (cw + SLOT_GAP);
        const off = !settings.prog || i >= settings.length;
        const lit = settings.prog && s?.slot === i;
        ctx.fillStyle = lit ? PORT_COLORS.midi : tokenColor(off ? "neutral-900" : "neutral-800");
        ctx.fillRect(x, y, cw, ch);
        if (s && s.clockSlot === i) {
          ctx.fillStyle = tokenColor("accent-400", 0.2);
          ctx.fillRect(x, y + ch - CLOCK_BAR, cw, CLOCK_BAR);
          ctx.fillStyle = tokenColor("accent-400");
          ctx.fillRect(x, y + ch - CLOCK_BAR, cw * s.clockFraction, CLOCK_BAR);
        }
        if (i === selected && settings.prog) {
          ctx.strokeStyle = tokenColor("accent-500");
          ctx.lineWidth = 1.5;
          ctx.strokeRect(x + 0.75, y + 0.75, cw - 1.5, ch - 1.5);
        }
        let t = labels[i].roman;
        if (ctx.measureText(t).width > cw - 3) t = (t.match(/^[b#]*(\d+|[ivIV]+)/) ?? [t])[0];
        ctx.fillStyle = tokenColor(lit ? "neutral-950" : off ? "neutral-600" : "neutral-300");
        ctx.fillText(t, x + cw / 2, y + ch / 2 + 0.5);
      }
    },
  });
  useEffect(() => slot.invalidate(), [propsKey, slot]);

  const slotAt = (clientX: number) => {
    const r = ref.current?.getBoundingClientRect();
    if (!r || r.width <= 0) return 0;
    return Math.max(0, Math.min(NUM_SLOTS - 1, Math.floor(((clientX - r.left) / r.width) * NUM_SLOTS)));
  };
  const [hover, setHover] = useState(-1);
  const hovered = hover >= 0 ? labels[hover] : undefined;
  const title = hovered
    ? `Slot ${hover + 1}: ${hovered.roman}${hovered.name ? ` ${hovered.name}` : ""}${hover >= settings.length ? ", past Length" : ""}. Click to edit.`
    : "Slots. Click to edit one.";
  return (
    <div
      ref={ref}
      className="nodrag arpeggiator-node__steps chord-node__slots"
      title={title}
      onPointerMove={(e) => setHover(slotAt(e.clientX))}
      onPointerLeave={() => setHover(-1)}
      onClick={(e) => onPick(slotAt(e.clientX))}
    />
  );
}

function nextText(s: ChordSettings, view: ChordView): string {
  if (!s.prog) return "Prog off. One chord per note";
  if (s.length < 2) return "One slot";
  if (s.advance === ADVANCE.step) return "Step picks the slot";
  if (s.advance === ADVANCE.keys) return "Keys pick the slot";
  if (s.advance === ADVANCE.note) return "Each new note moves on";
  const order = clockOrder(s);
  const at = order.indexOf(view.clockSlot >= 0 ? view.clockSlot : view.slot);
  const next = order[(at + 1) % order.length];
  const l = slotLabel(s, next, view.input >= 0 ? view.input : DEFAULT_INPUT, view.keyRoot);
  return `Next ${l.name || l.roman}, on the clock`;
}

function ChordNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = portsByDirection(data.ports, "in");
  const outputs = portsByDirection(data.ports, "out");
  const [tab, chooseTab] = useNodeTab<TabId>("chord", nodeId, "chord");
  const [editSlot, setEditSlot] = useState(0);
  const canExposeToGroup = data.parentGroupId !== 0;

  const byId = (paramId: number): ParamDescriptor | undefined => data.params.find((p) => p.id === paramId);
  const settings = readSettings(data.params);
  const view = useLiveSelector("chordStates", nodeId, viewOf, sameView);
  const input = view.input >= 0 ? view.input : DEFAULT_INPUT;
  const pitches = view.pitches ? view.pitches.split(",").map(Number) : [];

  const slotFields: SlotField[] = ["degree", "alter", "chord", "inversion", "beats", "mask"];
  const allSlotIds = Array.from({ length: NUM_SLOTS }, (_, n) => slotFields.map((f) => slotParamId(n, f))).flat();
  const groups: Record<TabId, number[]> = {
    chord: [PARAM.mode, PARAM.shape, PARAM.root, PARAM.scale, PARAM.size, PARAM.stack, PARAM.learnMask],
    prog: [PARAM.prog, PARAM.length, PARAM.step, PARAM.shift, PARAM.advance, PARAM.anchor, PARAM.quantize, PARAM.clockFrom],
    slot: allSlotIds,
    voicing: [PARAM.voicing, PARAM.inversion, PARAM.center, PARAM.offset, PARAM.register, PARAM.smooth, PARAM.bass, PARAM.omit],
    play: [PARAM.strum, PARAM.direction, PARAM.tilt, PARAM.humanize, PARAM.seed, PARAM.input, PARAM.onChange],
  };
  const order: TabId[] = ["chord", "prog", "slot", "voicing", "play"];
  const marks = useTabMarks(nodeId, data.params, order.map((t) => groups[t]));

  const valueOf = (paramId: number) => byId(paramId)?.value ?? 0;
  const dead = (paramId: number, node: ReactNode) => <Dead reason={deadReason(paramId, settings, valueOf)}>{node}</Dead>;
  const choice = (paramId: number, span: CellSpan = 1, chips = false, name?: string, labels?: readonly string[]) =>
    dead(
      paramId,
      <Choice
        nodeId={nodeId}
        param={byId(paramId)}
        span={span}
        chips={chips}
        name={name}
        labels={labels}
        canExposeToGroup={canExposeToGroup}
      />
    );
  const knob = (paramId: number) => dead(paramId, <Knob nodeId={nodeId} param={byId(paramId)} canExposeToGroup={canExposeToGroup} />);
  const toggle = (paramId: number) => {
    const p = byId(paramId);
    return p && dead(paramId, <ParamSwitch nodeId={nodeId} param={p} />);
  };
  const arm = (target: number) => void bridge.armChordLearn(nodeId, target);

  const pickSlot = (n: number) => {
    setEditSlot(n);
    chooseTab("slot");
  };

  const keyCells = (
    <>
      {choice(PARAM.root)}
      {choice(PARAM.scale, 2)}
    </>
  );
  const learnReset = byId(PARAM.learnMask)?.resetValue ?? DEFAULT_LEARN_MASK;
  const chordPanel =
    settings.mode === MODE.shape ? (
      <>
        {choice(PARAM.shape)}
        {keyCells}
      </>
    ) : settings.mode === MODE.scale ? (
      <>
        {keyCells}
        {choice(PARAM.size, 2, true)}
        {choice(PARAM.stack, 2, true)}
      </>
    ) : (
      <>
        {keyCells}
        <LearnButton armed={view.learn === LEARN_MAIN} onClick={() => arm(LEARN_MAIN)} title="Play a chord, then let go" />
        <ParamCell name="Shape">
          <button type="button" className={chipButtonClass("neutral")} onClick={() => void commitParam(nodeId, PARAM.learnMask, learnReset)}>
            Reset
          </button>
        </ParamCell>
        <MaskKeys mask={settings.learnMask} onToggle={(bit) => void commitParam(nodeId, PARAM.learnMask, settings.learnMask ^ (1 << bit))} />
      </>
    );

  const slot = settings.slots[editSlot];
  const beatsId = slotParamId(editSlot, "beats");
  const maskId = slotParamId(editSlot, "mask");
  const maxHalves = byId(beatsId)?.rangeEnd ?? 32;
  const panels: Record<TabId, ReactNode> = {
    chord: chordPanel,
    prog: (
      <>
        {toggle(PARAM.prog)}
        {choice(PARAM.length)}
        {knob(PARAM.step)}
        {knob(PARAM.shift)}
        {choice(PARAM.advance, 2, true)}
        {choice(PARAM.anchor)}
        {choice(PARAM.quantize)}
        {choice(PARAM.clockFrom)}
      </>
    ),
    slot: (
      <>
        {choice(slotParamId(editSlot, "degree"), 1, false, "Degree", degreeLabels(settings))}
        {choice(slotParamId(editSlot, "alter"), 1, true, "Alter", ALTER_LABELS)}
        {choice(slotParamId(editSlot, "chord"), 2, false, "Chord")}
        {choice(slotParamId(editSlot, "inversion"), 1, false, "Inv")}
        {dead(
          beatsId,
          <ParamCell name="Beats" span={2}>
            <DraftLengthField
              beats={slot.halves / 2}
              min={0.5}
              max={maxHalves / 2}
              onCommit={(b) => void commitParam(nodeId, beatsId, Math.max(1, Math.min(maxHalves, Math.round(b * 2))))}
            />
          </ParamCell>
        )}
        <LearnButton
          armed={view.learn === editSlot}
          onClick={() => arm(editSlot)}
          title={
            settings.anchorInput && settings.advance !== ADVANCE.keys
              ? "Play a chord as heard from the tonic. Anchor moves it with each note. Learn then moves to the next slot"
              : "Play a chord to fill this slot. Learn then moves to the next slot"
          }
        />
        {slot.chord === SLOT_CHORD_LEARNED && (
          <MaskKeys mask={slot.mask} onToggle={(bit) => void commitParam(nodeId, maskId, slot.mask ^ (1 << bit))} />
        )}
      </>
    ),
    voicing: (
      <>
        {choice(PARAM.voicing, 2)}
        {knob(PARAM.inversion)}
        {choice(PARAM.bass)}
        {choice(PARAM.register)}
        {Math.round(valueOf(PARAM.register)) === REGISTER.fixed ? knob(PARAM.center) : knob(PARAM.offset)}
        {toggle(PARAM.smooth)}
        {choice(PARAM.omit, 2, true)}
      </>
    ),
    play: (
      <>
        {knob(PARAM.strum)}
        {choice(PARAM.direction)}
        {knob(PARAM.tilt)}
        {knob(PARAM.humanize)}
        {knob(PARAM.seed)}
        {choice(PARAM.input, 2, true)}
        {choice(PARAM.onChange)}
      </>
    ),
  };

  const label = settings.prog && view.slot >= 0 ? slotLabel(settings, view.slot, input, view.keyRoot) : undefined;
  const name = view.rest ? "Rest" : chordName(view.root, pitches) || "No chord yet";
  const sub = label ? `${label.roman}, slot ${view.slot + 1}` : view.held ? "" : pitches.length ? "Last chord" : "Play a note";
  const mode = byId(PARAM.mode);
  const tabTitles: Record<TabId, [string, string]> = {
    chord: ["Chord", "How the chord is picked"],
    prog: ["Prog", "Progression and timing"],
    slot: [`Slot ${editSlot + 1}`, "The slot being edited"],
    voicing: ["Voicing", "Inversion, voicing and voice leading"],
    play: ["Play", "Strum, velocity and input"],
  };

  return (
    <div className={`chord-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Chord" />
      </div>

      <div className="node-box__ports">
        <div>{inputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
        <div>{outputs.map((p) => <PortRow key={p.id} port={p} id={String(p.id)} />)}</div>
      </div>

      <div className="tabbed-node__body node-box__params">
        <div className="tabbed-node__side">
          {mode && <Choice nodeId={nodeId} param={mode} span={2} chips canExposeToGroup={canExposeToGroup} />}
          <div className="chord-node__name">
            <b>{name}</b>
            <span>{sub}</span>
          </div>
          <NotesView nodeId={nodeId} />
          <KeyStrip pitches={pitches} held={view.held} root={view.root} />
          <SlotStrip
            nodeId={nodeId}
            settings={settings}
            selected={editSlot}
            input={input}
            keyRoot={view.keyRoot}
            onPick={pickSlot}
          />
          <div className="drum-synth-node__algo">{nextText(settings, view)}</div>
        </div>

        <div className="tabbed-node__main">
          <TabStrip
            size="node"
            tabs={order.map((t, i) => ({ id: t, label: tabTitles[t][0], title: tabTitles[t][1], mark: marks[i] }))}
            value={tab}
            onChange={chooseTab}
          />
          {/* Keyed so knob state never leaks between tabs or slots. */}
          <div key={`${tab}:${editSlot}:${settings.mode}:${Math.round(valueOf(PARAM.register))}`} className="tabbed-node__panel param-grid" role="tabpanel">
            {panels[tab]}
          </div>
        </div>
      </div>
    </div>
  );
}

export const ChordNode = memo(ChordNodeImpl);
