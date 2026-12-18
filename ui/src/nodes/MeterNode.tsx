/**
 * Meter node with five tabbed views.
 * meterSession owns latches and history across tab switches.
 * Its MeterProcessor pushes analysis at ~30Hz.
 * Resize previews, then commits once on release.
 */
import { memo, useRef } from "react";
import { NodeResizer, type NodeProps } from "@xyflow/react";
import { useGraphStore, type LoomNode } from "@/store";
import { commitParam } from "@/lib/params/commitParam";
import { NodeTitle, PortRow } from "@/nodes/DeviceNode";
import {
  AdvancedDbMeter,
  scaleFromIndex,
  ballisticsFromIndex,
  channelModeFromIndex,
  qualityFromIndex,
  SCALE_OPTIONS,
  BALLISTICS_OPTIONS,
  CHANNEL_MODE_OPTIONS,
  QUALITY_OPTIONS,
  type MeterChannelMode,
} from "@/nodes/meterShared";
import { MeterViewTabs, meterViewFromIndex } from "@/nodes/meter/MeterViewTabs";
import {
  SpectrumView,
  spectrumRangeFromIndex,
  spectrumShapeFromIndex,
  spectrumSlopeFromIndex,
  spectrumSpeedFromIndex,
  SPECTRUM_RANGE_OPTIONS,
  SPECTRUM_SHAPE_OPTIONS,
  SPECTRUM_SLOPE_OPTIONS,
  SPECTRUM_SPEED_OPTIONS,
} from "@/nodes/meter/SpectrumView";
import { LoudnessView, loudnessTargetFromIndex, LOUDNESS_TARGET_OPTIONS } from "@/nodes/meter/LoudnessView";
import { ScopeView } from "@/nodes/meter/ScopeView";
import { StereoView } from "@/nodes/meter/StereoView";
import { MeterStatusStrip } from "@/nodes/meter/MeterStatusStrip";
import type { ParamDescriptor } from "@/types";
import { useMeterSession, type MeterSession } from "@/nodes/meter/meterSession";

// Hand-synced with kMeter*ParamId in GraphTypes.h, AGENTS.md #8.
const VIEW_PARAM_ID = 603;
const SCALE_PARAM_ID = 600;
const BALLISTICS_PARAM_ID = 601;
const TARGET_PARAM_ID = 602;
const SPECTRUM_SLOPE_PARAM_ID = 604;
const SPECTRUM_HOLD_PARAM_ID = 605;
const SCOPE_WINDOW_PARAM_ID = 606;
const LOUDNESS_TARGET_PARAM_ID = 607;
const SCOPE_SYNC_PARAM_ID = 608;
const SCOPE_DIVISION_PARAM_ID = 609;
const SCOPE_MOD_PARAM_ID = 610;
const SCOPE_QUALITY_PARAM_ID = 611;
const SPECTRUM_QUALITY_PARAM_ID = 612;
const SPECTRUM_SHAPE_PARAM_ID = 613;
const RESET_ON_PLAY_PARAM_ID = 614;
const CHANNEL_MODE_PARAM_ID = 615;
const SPECTRUM_SPEED_PARAM_ID = 616;
const SPECTRUM_RANGE_PARAM_ID = 617;

// Views draw live data imperatively, so ticks never render.
function MeterViews({
  nodeId,
  session,
  params,
  activeViewName,
}: {
  nodeId: number;
  session: MeterSession;
  params: ParamDescriptor[];
  activeViewName: ReturnType<typeof meterViewFromIndex>;
}) {
  const byId = (paramId: number): ParamDescriptor | undefined => params.find((p) => p.id === paramId);
  const scaleParam = byId(SCALE_PARAM_ID);
  const ballisticsParam = byId(BALLISTICS_PARAM_ID);
  const targetParam = byId(TARGET_PARAM_ID);
  const spectrumSlopeParam = byId(SPECTRUM_SLOPE_PARAM_ID);
  const spectrumHoldParam = byId(SPECTRUM_HOLD_PARAM_ID);
  const scopeWindowParam = byId(SCOPE_WINDOW_PARAM_ID);
  const loudnessTargetParam = byId(LOUDNESS_TARGET_PARAM_ID);
  const scopeSyncParam = byId(SCOPE_SYNC_PARAM_ID);
  const scopeDivisionParam = byId(SCOPE_DIVISION_PARAM_ID);
  const scopeModParam = byId(SCOPE_MOD_PARAM_ID);
  const scopeQualityParam = byId(SCOPE_QUALITY_PARAM_ID);
  const spectrumQualityParam = byId(SPECTRUM_QUALITY_PARAM_ID);
  const spectrumShapeParam = byId(SPECTRUM_SHAPE_PARAM_ID);
  const resetOnPlayParam = byId(RESET_ON_PLAY_PARAM_ID);
  const channelModeParam = byId(CHANNEL_MODE_PARAM_ID);
  const spectrumSpeedParam = byId(SPECTRUM_SPEED_PARAM_ID);
  const spectrumRangeParam = byId(SPECTRUM_RANGE_PARAM_ID);
  const channelMode = channelModeFromIndex(channelModeParam?.value ?? 0);
  const setStepped = (param: ParamDescriptor | undefined, v: number) => {
    if (param) void commitParam(nodeId, param.id, v);
  };
  const onChannelModeChange = (mode: MeterChannelMode) => setStepped(channelModeParam, CHANNEL_MODE_OPTIONS.indexOf(mode));

  return (
    <div className="meter-node__meter">
      {activeViewName === "Level" ? (
        <AdvancedDbMeter
          source={session.source}
          state={session.level}
          scale={scaleFromIndex(scaleParam?.value ?? 0)}
          ballistics={ballisticsFromIndex(ballisticsParam?.value ?? 2)}
          channelLabels={channelMode === "Mid/Side" ? ["M", "S"] : ["L", "R"]}
          channelMode={channelMode}
          onChannelModeChange={onChannelModeChange}
          targetDb={targetParam?.value ?? -18}
          onScaleChange={(scale) => setStepped(scaleParam, SCALE_OPTIONS.indexOf(scale))}
          onBallisticsChange={(ballistics) => setStepped(ballisticsParam, BALLISTICS_OPTIONS.indexOf(ballistics))}
          onTargetChange={(db) => targetParam && useGraphStore.getState().setParamValueLive(nodeId, targetParam.id, db)}
          onTargetCommit={(db) => targetParam && void useGraphStore.getState().setParamValue(nodeId, targetParam.id, db)}
        />
      ) : activeViewName === "Spectrum" ? (
        <SpectrumView
          nodeId={nodeId}
          session={session}
          slope={spectrumSlopeFromIndex(spectrumSlopeParam?.value ?? 0)}
          hold={(spectrumHoldParam?.value ?? 0) >= 0.5}
          shape={spectrumShapeFromIndex(spectrumShapeParam?.value ?? 0)}
          quality={qualityFromIndex(spectrumQualityParam?.value ?? 0)}
          speed={spectrumSpeedFromIndex(spectrumSpeedParam?.value ?? 0)}
          range={spectrumRangeFromIndex(spectrumRangeParam?.value ?? 2)}
          channelMode={channelMode}
          onSpeedChange={(speed) => setStepped(spectrumSpeedParam, SPECTRUM_SPEED_OPTIONS.indexOf(speed))}
          onRangeChange={(range) => setStepped(spectrumRangeParam, SPECTRUM_RANGE_OPTIONS.indexOf(range))}
          onChannelModeChange={onChannelModeChange}
          onSlopeChange={(slope) => setStepped(spectrumSlopeParam, SPECTRUM_SLOPE_OPTIONS.indexOf(slope))}
          onHoldChange={(hold) => setStepped(spectrumHoldParam, hold ? 1 : 0)}
          onShapeChange={(shape) => setStepped(spectrumShapeParam, SPECTRUM_SHAPE_OPTIONS.indexOf(shape))}
          onQualityChange={(quality) => setStepped(spectrumQualityParam, QUALITY_OPTIONS.indexOf(quality))}
        />
      ) : activeViewName === "Loudness" ? (
        <LoudnessView
          nodeId={nodeId}
          session={session}
          target={loudnessTargetFromIndex(loudnessTargetParam?.value ?? 2)}
          resetOnPlay={(resetOnPlayParam?.value ?? 0) >= 0.5}
          onResetOnPlayChange={(on) => setStepped(resetOnPlayParam, on ? 1 : 0)}
          onTargetChange={(target) => setStepped(loudnessTargetParam, LOUDNESS_TARGET_OPTIONS.indexOf(target))}
        />
      ) : activeViewName === "Stereo" ? (
        <StereoView nodeId={nodeId} session={session} />
      ) : (
        <ScopeView
          nodeId={nodeId}
          sync={(scopeSyncParam?.value ?? 1) >= 0.5}
          division={scopeDivisionParam?.value ?? 3}
          mod={scopeModParam?.value ?? 0}
          quality={qualityFromIndex(scopeQualityParam?.value ?? 0)}
          windowMs={scopeWindowParam?.value ?? 30}
          onSyncChange={(sync) => setStepped(scopeSyncParam, sync ? 1 : 0)}
          onDivisionChange={(division) => setStepped(scopeDivisionParam, division)}
          onModChange={(mod) => setStepped(scopeModParam, mod)}
          onQualityChange={(quality) => setStepped(scopeQualityParam, QUALITY_OPTIONS.indexOf(quality))}
          onWindowMsChange={(ms) => setStepped(scopeWindowParam, ms)}
        />
      )}
    </div>
  );
}

function MeterNodeImpl({ id, data, selected }: NodeProps<LoomNode>) {
  const nodeId = Number(id);
  const inPort = data.ports.find((p) => p.direction === "in");
  const outPort = data.ports.find((p) => p.direction === "out");

  const setMeterSize = useGraphStore((s) => s.setMeterSize);

  const viewParam = data.params.find((p) => p.id === VIEW_PARAM_ID);
  // Owns latches and history across tab switches.
  const session = useMeterSession(nodeId);
  const activeView = viewParam?.value ?? 0;
  const activeViewName = meterViewFromIndex(activeView);

  const resizeStartPosition = useRef<{ x: number; y: number } | null>(null);
  const onNodeDragStop = useGraphStore((s) => s.onNodeDragStop);

  return (
    <>
      <NodeResizer
        minWidth={180}
        minHeight={220}
        isVisible={selected}
        handleClassName="node-resize-handle meter-node__resize-handle"
        lineClassName="node-resize-line meter-node__resize-line"
        onResizeStart={(_event, params) => {
          resizeStartPosition.current = { x: params.x, y: params.y };
        }}
        onResizeEnd={(_event, params) => {
          void setMeterSize(nodeId, params.width, params.height);

          const start = resizeStartPosition.current;
          resizeStartPosition.current = null;
          if (start != null && (start.x !== params.x || start.y !== params.y))
            void onNodeDragStop([{ nodeId: id, position: { x: params.x, y: params.y } }]);
        }}
      />
      <div className={`meter-node node-box ${selected ? "node-box--selected" : ""}`}>
        <div className="meter-node__header node-box__header">
          <NodeTitle nodeId={nodeId} name={data.name} fallback="Meter" />
        </div>

        <div className="meter-node__ports node-box__ports">
          <div>{inPort && <PortRow port={inPort} id={String(inPort.id)} />}</div>
          <div>{outPort && <PortRow port={outPort} id={String(outPort.id)} />}</div>
        </div>

        <MeterViewTabs
            activeView={activeView}
            onSelect={(index) => viewParam && void commitParam(nodeId, viewParam.id, index)}
          />

        {activeViewName !== "Level" && <MeterStatusStrip nodeId={nodeId} session={session} />}

        <MeterViews nodeId={nodeId} session={session} params={data.params} activeViewName={activeViewName} />
      </div>
    </>
  );
}

export const MeterNode = memo(MeterNodeImpl);
