/**
 * The Piano Input node — a hardware MIDI controller source. No inputs of any
 * kind; one "MIDI Out" port. The dropdown picks a juce::MidiInput device (a
 * piano / pad controller) and every message it sends is forwarded, unchanged,
 * out that port — wire it into a Sampler, an Oscillator, a plugin's MIDI In,
 * a MIDI Switch, etc. See Source/Nodes/PianoInputProcessor.h.
 *
 * Deliberately independent of Settings > MIDI: that global device
 * (MidiControllerHub) exists only for MIDI Learn capture. This node opens its
 * OWN juce::MidiInput, so two Piano Input nodes may select the same device,
 * different devices, or the same device Settings also has open.
 *
 * The device catalogue itself is the SAME one Settings' MIDI tab lists from
 * (store.midiDeviceOptions, populated by fetchMidiDeviceOptions() and kept
 * live across hot-plug by the store's own global onMidiDeviceUpdate
 * subscription — see store.ts's initBridgeSubscriptions). This node calls
 * fetchMidiDeviceOptions() on mount so the list is populated even when that
 * tab was never opened. Which device THIS node forwards is its own persisted
 * per-node choice (data.midiInputDeviceId), unrelated to the tab's
 * openIdentifier.
 *
 * Timing is a stepped param (PianoInputProcessor::timingParamId): Direct
 * puts each message at the start of the next block, Stable places it at its
 * own time with one buffer of fixed latency, so a played phrase keeps its
 * feel. The shared ParamKnob draws it as a select.
 */
import { memo, useEffect, useState } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { SearchableSelect } from "@/lib/SearchableSelect";
import type { PortDescriptor } from "@/types";

const TIMING_PARAM_ID = 1;

function PianoInputNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const outputs = data.ports.filter((p: PortDescriptor) => p.direction === "out");
  const timing = data.params.find((p) => p.id === TIMING_PARAM_ID);

  const midiDeviceOptions = useGraphStore((s) => s.midiDeviceOptions);
  const fetchMidiDeviceOptions = useGraphStore((s) => s.fetchMidiDeviceOptions);
  const setPianoInputDevice = useGraphStore((s) => s.setPianoInputDevice);

  const [deviceError, setDeviceError] = useState<string | null>(null);

  useEffect(() => {
    void fetchMidiDeviceOptions();
  }, [fetchMidiDeviceOptions]);

  const devices = midiDeviceOptions?.devices ?? [];
  const selectedId = data.midiInputDeviceId ?? "";
  const selectedName = data.midiInputDeviceName ?? "";
  const isDisconnected =
    selectedId !== "" && !devices.some((d) => d.identifier === selectedId);

  async function changeDevice(identifier: string) {
    const result = await setPianoInputDevice(nodeId, identifier);
    setDeviceError(result.ok ? null : (result.error ?? "Failed to open device"));
  }

  return (
    <div className={`piano-input-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="piano-input-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Piano Input" />
      </div>

      <div className="piano-input-node__ports node-box__ports">
        <div />
        <div>
          {outputs.map((p) => (
            <PortRow key={p.id} port={p} id={String(p.id)} />
          ))}
        </div>
      </div>

      <div className="piano-input-node__body node-box__params">
        <ParamCell name="Input device" span="full">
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

        {timing && (
          <ParamKnob
            nodeId={nodeId}
            paramId={timing.id}
            name={timing.name}
            value={timing.value}
            rangeStart={timing.rangeStart}
            rangeEnd={timing.rangeEnd}
            resetValue={timing.resetValue}
            stepped={timing.stepped}
            logarithmic={timing.logarithmic}
            mappedControlPort={timing.mappedControlPort}
            kind="pianoInput"
            exposedToGroup={timing.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
          />
        )}

        {devices.length === 0 && (
          <div className="piano-input-node__hint">No MIDI input devices found.</div>
        )}
        {isDisconnected && (
          <div className="piano-input-node__reconnecting">
            Reconnecting to “{selectedName || selectedId}” — will reopen automatically once it's plugged
            back in.
          </div>
        )}
        {deviceError && <div className="status-banner status-banner--error status-banner--compact">{deviceError}</div>}
      </div>
    </div>
  );
}

export const PianoInputNode = memo(PianoInputNodeImpl);
