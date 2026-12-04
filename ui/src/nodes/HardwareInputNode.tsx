/**
 * Hardware Input node: device input channels as stereo.
 * Device comes from Settings; Channel picks pair or mono.
 * Meter reads the processor level, so unwired shows signal.
 * Param ids are hand-synced with HardwareInputProcessor.h.
 */
import { memo, useEffect } from "react";
import type { NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { useLiveSelector } from "@/live/useLive";
import { NodeTitle, ParamCell, ParamKnob, PortRow } from "@/nodes/DeviceNode";
import { ChannelDbMeter, nodeStateChannelSource } from "@/nodes/meterShared";
import { Select, type SelectOption } from "@/lib/Select";
import type { PortDescriptor } from "@/types";

const CHANNEL_PARAM_ID = 1;
const GAIN_PARAM_ID = 2;

// HardwareInputBus::maxChannels / 2.
const STEREO_CHOICES = 32;

// JUCE's generic names add nothing.
function isGenericName(name: string): boolean {
  return /^(input|in)?\s*(channel)?\s*\d+$/i.test(name.trim());
}

function channelLabel(index: number, names: string[]): string {
  const name = names[index];
  return name && !isGenericName(name) ? `${index + 1}: ${name}` : `${index + 1}`;
}

function choiceLabel(choice: number, names: string[]): string {
  if (choice < STEREO_CHOICES) return `${choice * 2 + 1}/${choice * 2 + 2} stereo`;
  return `${channelLabel(choice - STEREO_CHOICES, names)} mono`;
}

// Includes a missing saved choice, never a blank trigger.
function channelOptions(names: string[], current: number): SelectOption[] {
  const options: SelectOption[] = [];
  for (let k = 0; k * 2 + 1 < names.length; k++) options.push({ value: k, label: choiceLabel(k, names) });
  for (let c = 0; c < names.length; c++)
    options.push({ value: STEREO_CHOICES + c, label: choiceLabel(STEREO_CHOICES + c, names) });
  if (!options.some((o) => o.value === current))
    options.unshift({ value: current, label: `${choiceLabel(current, names)} (not on device)` });
  return options;
}

function HardwareInputNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const outputs = data.ports.filter((p: PortDescriptor) => p.direction === "out");
  const channelParam = data.params.find((p) => p.id === CHANNEL_PARAM_ID);
  const gainParam = data.params.find((p) => p.id === GAIN_PARAM_ID);

  const audioDeviceSettings = useGraphStore((s) => s.audioDeviceSettings);
  const fetchAudioDeviceSettings = useGraphStore((s) => s.fetchAudioDeviceSettings);
  const setParamValue = useGraphStore((s) => s.setParamValue);
  const setParamValueLive = useGraphStore((s) => s.setParamValueLive);

  useEffect(() => {
    void fetchAudioDeviceSettings();
  }, [fetchAudioDeviceSettings]);

  // True until first push, avoiding a warning flash.
  const sourcePresent = useLiveSelector("hardwareInputStates", nodeId, (v) => v?.sourcePresent ?? true);

  const names = audioDeviceSettings?.inputChannelNames ?? [];
  const hasInputDevice = audioDeviceSettings === null || names.length > 0;
  const choice = Math.round(channelParam?.value ?? 0);

  function changeChannel(value: number) {
    setParamValueLive(nodeId, CHANNEL_PARAM_ID, value);
    void setParamValue(nodeId, CHANNEL_PARAM_ID, value);
  }

  return (
    <div className={`hardware-input-node node-box ${selected ? "node-box--selected" : ""}`}>
      <div className="hardware-input-node__header node-box__header">
        <NodeTitle nodeId={nodeId} name={data.name} fallback="Hardware Input" />
      </div>

      <div className="hardware-input-node__ports node-box__ports">
        <div />
        <div>
          {outputs.map((p) => (
            <PortRow key={p.id} port={p} id={String(p.id)} />
          ))}
        </div>
      </div>

      <div className="hardware-input-node__body node-box__params">
        <ParamCell name="Channels" span="full">
          <Select options={channelOptions(names, choice)} value={choice} onChange={changeChannel} />
        </ParamCell>

        {gainParam && (
          <ParamKnob
            nodeId={nodeId}
            paramId={gainParam.id}
            name={gainParam.name}
            value={gainParam.value}
            rangeStart={gainParam.rangeStart}
            rangeEnd={gainParam.rangeEnd}
            resetValue={gainParam.resetValue}
            stepped={gainParam.stepped}
            logarithmic={gainParam.logarithmic}
            mappedControlPort={gainParam.mappedControlPort}
            kind="hardwareInput"
            exposedToGroup={gainParam.exposedToGroup}
            canExposeToGroup={data.parentGroupId !== 0}
            layout="row"
            trail={
              <ChannelDbMeter
                source={nodeStateChannelSource("hardwareInputStates", nodeId)}
                disabledTitle={hasInputDevice && sourcePresent ? undefined : "No input signal"}
              />
            }
          />
        )}

        {!hasInputDevice ? (
          <div className="hardware-input-node__hint">No input device. Choose one in Settings, Audio.</div>
        ) : (
          !sourcePresent && (
            <div className="hardware-input-node__hint">This device has no such channel.</div>
          )
        )}
      </div>
    </div>
  );
}

export const HardwareInputNode = memo(HardwareInputNodeImpl);
