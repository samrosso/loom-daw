/**
 * The MIDI Output node: a hardware MIDI destination. One MIDI In, no
 * outputs. Everything arriving on MIDI In goes to the juce::MidiOutput
 * device picked here. See Source/Nodes/MidiOutputProcessor.h.
 *
 * The device list is midiDeviceOptions.outputDevices, the same catalogue
 * Piano Input reads its inputs from, kept live across hot-plug by the
 * store's onMidiDeviceUpdate subscription. The node's own choice is
 * data.midiOutputDeviceId, persisted per node.
 *
 * Channel, Clock and Panic on Stop are ordinary stepped params, so the
 * shared ParamKnob draws a select and two switches. Offset is a plain knob
 * in ms, a trim on top of the automatic latency compensation. Param ids are
 * MidiOutputProcessor.h's, hand-synced (AGENTS.md gotcha 8).
 *
 * Opening a device can take most of a second, so it runs in the background
 * and the picker shows "Opening…" until the call resolves.
 */
import { memo, useEffect, useState } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { SearchableSelect } from "@/lib/SearchableSelect";
import type { ParamDescriptor, PortDescriptor } from "@/types";

const CHANNEL_PARAM_ID = 1;
const CLOCK_PARAM_ID = 2;
const PANIC_PARAM_ID = 3;
const OFFSET_PARAM_ID = 4;

function MidiOutputNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inputs = data.ports.filter((p: PortDescriptor) => p.direction === "in");
  const canExposeToGroup = data.parentGroupId !== 0;

  const midiDeviceOptions = useGraphStore((s) => s.midiDeviceOptions);
  const fetchMidiDeviceOptions = useGraphStore((s) => s.fetchMidiDeviceOptions);
  const setMidiOutputDevice = useGraphStore((s) => s.setMidiOutputDevice);

  const [deviceError, setDeviceError] = useState<string | null>(null);
  const [opening, setOpening] = useState<string | null>(null);

  useEffect(() => {
    void fetchMidiDeviceOptions();
  }, [fetchMidiDeviceOptions]);

  const devices = midiDeviceOptions?.outputDevices ?? [];
  const selectedId = data.midiOutputDeviceId ?? "";
  const selectedName = data.midiOutputDeviceName ?? "";
  const isDisconnected =
    midiDeviceOptions !== null && selectedId !== "" && !devices.some((d) => d.identifier === selectedId);

  async function changeDevice(identifier: string) {
    setOpening(identifier === "" ? null : identifier);
    const result = await setMidiOutputDevice(nodeId, identifier);
    // A newer pick owns the outcome, and its own call clears `opening`.
    if (result.superseded) return;
    setOpening(null);
    setDeviceError(result.ok ? null : (result.error ?? "Failed to open device"));
  }

  const knob = (p: ParamDescriptor | undefined) =>
    p && (
      <ParamKnob
        key={p.id}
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
        kind="midiOutput"
        exposedToGroup={p.exposedToGroup}
        canExposeToGroup={canExposeToGroup}
      />
    );
  const byId = (paramId: number) => data.params.find((p) => p.id === paramId);

  return (
    <div className={`midi-output-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="midi-output-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="MIDI Output" />
      </div>

      <div className="midi-output-node__ports node-box__ports">
        <div>
          {inputs.map((p) => (
            <PortRow key={p.id} port={p} id={String(p.id)} />
          ))}
        </div>
        <div />
      </div>

      <div className="midi-output-node__body node-box__params">
        <ParamCell name="Device" span="full">
          <SearchableSelect
            value={selectedId}
            options={[
              { value: "", label: "None" },
              ...devices.map((d) => ({ value: d.identifier, label: d.name })),
            ]}
            onChange={(identifier) => void changeDevice(identifier)}
            placeholder="Search devices…"
          />
        </ParamCell>

        {knob(byId(CHANNEL_PARAM_ID))}
        {knob(byId(CLOCK_PARAM_ID))}
        {knob(byId(PANIC_PARAM_ID))}
        {knob(byId(OFFSET_PARAM_ID))}

        {opening !== null && (
          <div className="midi-output-node__hint">
            Opening “{devices.find((d) => d.identifier === opening)?.name ?? opening}”…
          </div>
        )}

        {midiDeviceOptions !== null && devices.length === 0 && (
          <div className="midi-output-node__hint">No MIDI output devices found.</div>
        )}
        {isDisconnected && (
          <div className="midi-output-node__reconnecting">
            “{selectedName || selectedId}” is unplugged. It reopens when it comes back.
          </div>
        )}
        {deviceError && <div className="midi-output-node__error">{deviceError}</div>}
      </div>
    </div>
  );
}

export const MidiOutputNode = memo(MidiOutputNodeImpl);
