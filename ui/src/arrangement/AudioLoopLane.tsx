/**
 * An Audio Loop lane in the Arrangement panel: a header row for the node,
 * then one row per track of the node, edited in place.
 *
 * The lane itself holds no clips. The track rows are the Audio Loop editor
 * embedded at the arrangement's own geometry (AudioLoopEditorPanel's
 * `embed` mode), so every gesture of the docked editor works here and both
 * edit the same node data through setAudioLoopTracks. Having the lane puts
 * the node in arrangement mode on the audio side: its clips play once at
 * their song position (AudioLoopProcessor::setArrangementMode).
 */
import { memo } from "react";
import type { LoomNode } from "@/store";
import { PORT_COLORS } from "@/lib/portColors";
import { audioLoopClipColour } from "@/nodes/audioLoopShared";
import { AudioLoopEditorPanel, type AudioLoopEmbed } from "@/nodes/AudioLoopEditor";
import { AUDIO_LOOP_HEADER_HEIGHT } from "@/arrangement/arrangementMath";

export interface AudioLoopLaneProps {
  node: LoomNode | undefined;
  nodeId: number;
  label: string;
  groupPath: string;
  colour: string;
  collapsed: boolean;
  trackHeight: number;
  labelWidth: number;
  pxPerBeat: number;
  gridBeats: number;
  viewBeats: number;
  onActivate: () => void;
  // The panel-wide selection, see AudioLoopEmbed.
  selection: Pick<
    AudioLoopEmbed,
    "selectedIds" | "onSelect" | "dragDeltaBeats" | "previewEdit" | "beginGroupDrag" | "groupAction" | "onOwnCopy"
  >;
  onLabelPointerDown: (e: React.PointerEvent) => void;
  onResizePointerDown: (e: React.PointerEvent) => void;
  onToggleCollapsed: () => void;
  onAddTrack: () => void;
  onLabelContextMenu: (e: React.MouseEvent) => void;
}

// Every clip of every track squeezed into the header row: what a collapsed
// lane shows, and a quick map of the whole loop while expanded.
const Overview = memo(function Overview({ node, pxPerBeat }: { node: LoomNode | undefined; pxPerBeat: number }) {
  const tracks = node?.data.audioLoopTracks ?? [];
  if (tracks.length === 0) return null;
  const band = 100 / tracks.length;
  return (
    <>
      {tracks.map((t, i) =>
        t.clips.map((c, j) => (
          <div
            key={`${i}:${j}:${c.startBeat}`}
            className={`arrangement-audio-loop__overview-clip ${c.muted || t.muted ? "arrangement-audio-loop__overview-clip--muted" : ""}`}
            style={{
              left: c.startBeat * pxPerBeat,
              width: Math.max(2, c.lengthBeats * pxPerBeat),
              top: `calc(3px + (100% - 6px) * ${(i * band) / 100})`,
              height: `calc((100% - 6px) * ${band / 100})`,
              ["--arrangement-item-color" as string]: audioLoopClipColour(c, t, i),
            }}
          />
        ))
      )}
    </>
  );
});

export function AudioLoopLane(props: AudioLoopLaneProps) {
  const { node, nodeId, label, groupPath, colour, collapsed, trackHeight, labelWidth, pxPerBeat } = props;
  const trackCount = node?.data.audioLoopTracks?.length ?? 0;
  const fullName = `${groupPath ? groupPath + " / " : ""}${label}`;

  return (
    <div className={`arrangement-audio-loop ${collapsed ? "arrangement-audio-loop--collapsed" : ""}`}>
      <div className="arrangement-timeline__row arrangement-lane arrangement-audio-loop__header" style={{ height: AUDIO_LOOP_HEADER_HEIGHT }}>
        <div
          className="arrangement-timeline__label arrangement-lane__label"
          style={{ ["--arrangement-lane-color" as string]: colour }}
          onPointerDown={props.onLabelPointerDown}
          onContextMenu={props.onLabelContextMenu}
          title={`${fullName}: click to select, drag to reorder. Its tracks play once on the song timeline.`}
        >
          <button
            type="button"
            className="arrangement-lane__collapse"
            onPointerDown={(e) => e.stopPropagation()}
            onClick={props.onToggleCollapsed}
            title={collapsed ? "Show the tracks" : "Hide the tracks"}
          >
            <svg
              width="8"
              height="8"
              viewBox="0 0 8 8"
              className={`arrangement-lane__chevron ${collapsed ? "arrangement-lane__chevron--collapsed" : ""}`}
            >
              <path d="M1 2.5 L4 5.5 L7 2.5" fill="none" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
            </svg>
          </button>
          <span className="arrangement-lane__tag" style={{ color: PORT_COLORS.audio }}>
            L
          </span>
          <span className="arrangement-lane__name">
            {groupPath && <span className="arrangement-lane__path">{groupPath} / </span>}
            {label}
            <span className="arrangement-audio-loop__count">
              {trackCount} track{trackCount === 1 ? "" : "s"}
            </span>
          </span>
          <button
            type="button"
            className="arrangement-audio-loop__add chip-button chip-button--neutral"
            onPointerDown={(e) => e.stopPropagation()}
            onClick={props.onAddTrack}
            title="Add a track to this Audio Loop"
          >
            +
          </button>
          {!collapsed && (
            <div className="arrangement-lane__resize" onPointerDown={props.onResizePointerDown} title="Drag to resize the tracks" />
          )}
        </div>
        <div className="arrangement-lane__cells arrangement-audio-loop__overview">
          <Overview node={node} pxPerBeat={pxPerBeat} />
        </div>
      </div>
      {!collapsed && node && (
        <AudioLoopEditorPanel
          nodeId={nodeId}
          embed={{
            pxPerBeat,
            gridBeats: props.gridBeats,
            viewBeats: props.viewBeats,
            trackHeight,
            labelWidth,
            onActivate: props.onActivate,
            ...props.selection,
          }}
        />
      )}
    </div>
  );
}
