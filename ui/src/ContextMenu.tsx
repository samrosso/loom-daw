/**
 * Right-click menus for the canvas.
 * Radix handles positioning and viewport flipping.
 */
import * as RadixContextMenu from "@radix-ui/react-context-menu";
import { Fragment, useRef, type ReactNode } from "react";
import { useGraphStore, useNodesIgnoringPosition } from "@/store";
import { openFreezeDialog } from "@/FreezeDialog";
import { canFreeze as canFreezeNode, freezeTargets } from "@/lib/freezeLock";
import { LABELS } from "@/Palette";
import { PALETTE_KINDS, type PaletteNodeKind } from "@/types";
import { ColorSwatchGrid } from "@/lib/ColorSwatchGrid";
import { alignedPositions, type AlignMode } from "@/lib/alignNodes";

export const Root = RadixContextMenu.Root;
export const Trigger = RadixContextMenu.Trigger;
// Raw `<Sub>` for AudioLoop's Stretch submenu.
export const Sub = RadixContextMenu.Sub;

// Exported so other editors reuse the same menu chrome.
export function Content({
  children,
  onCloseAutoFocus,
}: {
  children: ReactNode;
  // A popover-opening menu item takes focus from the trigger.
  onCloseAutoFocus?: (event: Event) => void;
}) {
  return (
    <RadixContextMenu.Portal>
      <RadixContextMenu.Content
        collisionPadding={8}
        onCloseAutoFocus={onCloseAutoFocus}
        className="context-menu__content popup-surface popup-menu popup-surface--wide"
      >
        {children}
      </RadixContextMenu.Content>
    </RadixContextMenu.Portal>
  );
}

export function Item({
  children,
  shortcut,
  onSelect,
  disabled,
  danger,
}: {
  children: ReactNode;
  shortcut?: string;
  onSelect: () => void;
  disabled?: boolean;
  danger?: boolean;
}) {
  return (
    <RadixContextMenu.Item
      disabled={disabled}
      onSelect={onSelect}
      className={`context-menu__item popup-surface__item ${
        danger ? "context-menu__item--danger" : ""
      }`}
    >
      <span>{children}</span>
      {shortcut && <span className="context-menu__shortcut">{shortcut}</span>}
    </RadixContextMenu.Item>
  );
}

export function Separator() {
  return <RadixContextMenu.Separator className="context-menu__separator" />;
}

export function SubTrigger({ children }: { children: ReactNode }) {
  return (
    <RadixContextMenu.SubTrigger className="context-menu__sub-trigger popup-surface__item">
      {children}
      <span className="context-menu__shortcut">▸</span>
    </RadixContextMenu.SubTrigger>
  );
}

// "always" lets tall submenus slide back on screen.
export function SubContent({ children }: { children: ReactNode }) {
  return (
    <RadixContextMenu.Portal>
      <RadixContextMenu.SubContent
        sticky="always"
        collisionPadding={8}
        className="context-menu__content context-menu__content--sub popup-surface popup-menu"
      >
        {children}
      </RadixContextMenu.SubContent>
    </RadixContextMenu.Portal>
  );
}

// Node colour menu for all `nodeIds`.
// Swatch state shows only a shared colour.
function NodeColorMenu({ nodeIds }: { nodeIds: number[] }) {
  const nodes = useNodesIgnoringPosition();
  const setNodeColor = useGraphStore((s) => s.setNodeColor);
  const colors = nodes.filter((n) => nodeIds.includes(Number(n.id))).map((n) => n.data.nodeColor);
  const currentColor = colors.length > 0 && colors.every((c) => c === colors[0]) ? colors[0] : undefined;
  const anyColored = colors.some((c) => !!c);
  const selectedIds = nodeIds;
  const customInputRef = useRef<HTMLInputElement>(null);

  return (
    <RadixContextMenu.Sub>
      <SubTrigger>Color</SubTrigger>
      <SubContent>
        <ColorSwatchGrid
          current={currentColor}
          onPick={(hex) => void setNodeColor(selectedIds, hex)}
          renderSwatch={({ hex, className, style, onPick }) => (
            <RadixContextMenu.Item onSelect={onPick} className={className} style={style} aria-label={hex} title={hex} />
          )}
        />
        <Separator />
        <RadixContextMenu.Item
          className="context-menu__item popup-surface__item"
          onSelect={(event) => {
            // Keep the menu open: the colour input must stay mounted.
            event.preventDefault();
            customInputRef.current?.click();
          }}
        >
          <span>Custom…</span>
        </RadixContextMenu.Item>
        <input
          ref={customInputRef}
          type="color"
          className="context-menu__color-custom-input"
          value={currentColor ?? "#3b82f6"}
          onChange={(e) => void setNodeColor(selectedIds, e.target.value)}
          aria-label="Custom node color"
        />
        {anyColored && <Item onSelect={() => void setNodeColor(selectedIds, null)}>Reset Color</Item>}
      </SubContent>
    </RadixContextMenu.Sub>
  );
}

// Single node only. Selections use SelectionMenuContent.
export function NodeMenuContent({ nodeId }: { nodeId: number }) {
  const selectedIds = [nodeId];
  const duplicateNodes = useGraphStore((s) => s.duplicateNodes);
  const copySelection = useGraphStore((s) => s.copySelection);
  const dissolveNode = useGraphStore((s) => s.dissolveNode);
  const canDissolve = useGraphStore((s) => s.canDissolve(nodeId));
  const removeNode = useGraphStore((s) => s.onNodesDelete);
  const savePreset = useGraphStore((s) => s.savePreset);
  const makeDefaultPreset = useGraphStore((s) => s.makeDefaultPreset);
  const saveGroupPreset = useGraphStore((s) => s.saveGroupPreset);
  const ungroupSelection = useGraphStore((s) => s.ungroupSelection);
  const enterGroup = useGraphStore((s) => s.enterGroup);
  const setNodeInOverview = useGraphStore((s) => s.setNodeInOverview);
  const setNodeAudioThreadOnly = useGraphStore((s) => s.setNodeAudioThreadOnly);
  const setNodeInArrangement = useGraphStore((s) => s.setNodeInArrangement);
  const arrangementLanes = useGraphStore((s) => s.arrangement.lanes);
  const convertResamplerToSampler = useGraphStore((s) => s.convertResamplerToSampler);
  const unfreezeNode = useGraphStore((s) => s.unfreezeNode);
  const nodes = useNodesIgnoringPosition();

  const node = nodes.find((n) => Number(n.id) === nodeId);
  const isGroup = node?.data.kind === "group";
  // Unfreeze from any member. The backend explains refusals.
  const isFrozen = node?.data.frozenBy !== undefined;
  const canFreeze = canFreezeNode(node?.data);
  // Label follows the clicked node, action hits all selected.
  const isInOverview = !!node?.data.inOverview;
  // Same pattern for the audio-thread flag.
  const isPlugin = node?.data.kind === "plugin";
  const isAudioThreadOnly = !!node?.data.audioThreadOnly;
  const selectedPluginIds = selectedIds.filter((id) => nodes.find((n) => Number(n.id) === id)?.data.kind === "plugin");
  // Notes have their own colour system.
  const isNote = node?.data.kind === "note";
  // Switches, Audio Loops and Piano Rolls arrange.
  const isArrangeable = (kind: string | undefined) =>
    kind === "midiSwitch" ||
    kind === "audioSwitch" ||
    kind === "modSwitch" ||
    kind === "audioLoop" ||
    kind === "pianoroll";
  const isSwitch = isArrangeable(node?.data.kind);
  const isInArrangement = arrangementLanes.some((l) => l.kind !== "automation" && l.nodeId === nodeId);
  const selectedSwitchIds = selectedIds.filter((id) => {
    const kind = nodes.find((n) => Number(n.id) === id)?.data.kind;
    return isArrangeable(kind);
  });
  // Convert and Copy need a selected section.
  const isResampler = node?.data.kind === "resampler";
  const hasResamplerSection =
    isResampler &&
    (node?.data.resamplerSelectedSection ?? -1) >= 0 &&
    (node?.data.resamplerSelectedSection ?? -1) < (node?.data.resamplerSections?.length ?? 0);

  return (
    <Content>
      <Item shortcut="Ctrl+D" onSelect={() => void duplicateNodes(selectedIds, { x: 24, y: 24 })}>
        Duplicate
      </Item>
      <Item shortcut="Ctrl+C" onSelect={copySelection}>
        Copy
      </Item>
      <Item shortcut="Ctrl+X" disabled={!canDissolve} onSelect={() => void dissolveNode(nodeId)}>
        Dissolve
      </Item>
      <Item
        disabled={!PALETTE_KINDS.includes(node?.data.kind as PaletteNodeKind)}
        onSelect={() => void savePreset(nodeId)}
      >
        Save as Preset
      </Item>
      <Item
        disabled={!PALETTE_KINDS.includes(node?.data.kind as PaletteNodeKind)}
        onSelect={() => void makeDefaultPreset(nodeId)}
      >
        Make Default Preset
      </Item>
      <Item onSelect={() => void setNodeInOverview(selectedIds, !isInOverview)}>
        {isInOverview ? "Remove from Overview" : "Add to Overview"}
      </Item>
      {isPlugin && (
        <Item onSelect={() => void setNodeAudioThreadOnly(selectedPluginIds, !isAudioThreadOnly)}>
          {isAudioThreadOnly ? "Allow Worker Threads" : "Audio Thread Only"}
        </Item>
      )}
      {isSwitch && (
        <Item onSelect={() => void setNodeInArrangement(selectedSwitchIds, !isInArrangement)}>
          {isInArrangement ? "Remove from Arrangement" : "Add to Arrangement"}
        </Item>
      )}
      {!isNote && <NodeColorMenu nodeIds={selectedIds} />}
      {(canFreeze || isFrozen) && (
        <Item onSelect={() => (isFrozen ? void unfreezeNode(nodeId) : openFreezeDialog(nodeId))}>
          {isFrozen ? "Unfreeze" : "Freeze…"}
        </Item>
      )}
      {isResampler && (
        <>
          <Separator />
          <Item
            disabled={!hasResamplerSection}
            onSelect={() => void convertResamplerToSampler(nodeId, false)}
          >
            Copy to Sampler
          </Item>
          <Item
            disabled={!hasResamplerSection}
            onSelect={() => void convertResamplerToSampler(nodeId, true)}
          >
            Convert to Sampler
          </Item>
        </>
      )}
      {isGroup && (
        <>
          <Item onSelect={() => enterGroup(nodeId)}>Enter Group</Item>
          <Item onSelect={() => void ungroupSelection(nodeId)}>Ungroup</Item>
          <Item onSelect={() => void saveGroupPreset(nodeId)}>Save Group as Preset</Item>
        </>
      )}
      <Separator />
      <Item
        shortcut="Del"
        danger
        onSelect={() => {
          const toRemove = nodes.filter((n) => selectedIds.includes(Number(n.id)));
          if (toRemove.length > 0) void removeNode(toRemove);
        }}
      >
        Delete
      </Item>
    </Content>
  );
}

// Menu for selections of two or more.
// Single-node items stay on NodeMenuContent.
const ALIGN_ITEMS: { mode: AlignMode; label: string; min: number }[] = [
  { mode: "left", label: "Align Left", min: 2 },
  { mode: "center", label: "Align Center", min: 2 },
  { mode: "right", label: "Align Right", min: 2 },
  { mode: "top", label: "Align Top", min: 2 },
  { mode: "middle", label: "Align Middle", min: 2 },
  { mode: "bottom", label: "Align Bottom", min: 2 },
  { mode: "distribute-h", label: "Distribute Horizontally", min: 3 },
  { mode: "distribute-v", label: "Distribute Vertically", min: 3 },
];

export function SelectionMenuContent({ nodeIds }: { nodeIds: number[] }) {
  const duplicateNodes = useGraphStore((s) => s.duplicateNodes);
  const copySelection = useGraphStore((s) => s.copySelection);
  const groupSelection = useGraphStore((s) => s.groupSelection);
  const ungroupSelection = useGraphStore((s) => s.ungroupSelection);
  const removeNodes = useGraphStore((s) => s.onNodesDelete);
  const setNodeInOverview = useGraphStore((s) => s.setNodeInOverview);
  const onNodesChange = useGraphStore((s) => s.onNodesChange);
  const onNodeDragStop = useGraphStore((s) => s.onNodeDragStop);
  const nodes = useNodesIgnoringPosition();

  const selected = nodes.filter((n) => nodeIds.includes(Number(n.id)));
  // Same exclusion NodeMenuContent applies: a Note's color lives elsewhere.
  const colorableIds = selected.filter((n) => n.data.kind !== "note").map((n) => Number(n.id));
  const allInOverview = selected.length > 0 && selected.every((n) => !!n.data.inOverview);
  const allGroups = selected.length > 0 && selected.every((n) => n.data.kind === "group");
  // One freeze per selected chain end. Read fresh on open.
  const freezeIds = freezeTargets(nodeIds, nodes, useGraphStore.getState().edges);

  // Move locally, then persist like a drag.
  // Positions are read fresh. `nodes` ignores them.
  const align = (mode: AlignMode) => {
    const current = useGraphStore.getState().nodes.filter((n) => nodeIds.includes(Number(n.id)));
    const moved = alignedPositions(current, mode);
    if (moved.length === 0) return;
    onNodesChange(moved.map(({ nodeId, position }) => ({ type: "position", id: nodeId, position })));
    void onNodeDragStop(moved);
  };

  return (
    <Content>
      <RadixContextMenu.Label className="context-menu__label">{nodeIds.length} nodes selected</RadixContextMenu.Label>
      <Separator />
      <Item shortcut="Ctrl+D" onSelect={() => void duplicateNodes(nodeIds, { x: 24, y: 24 })}>
        Duplicate
      </Item>
      <Item shortcut="Ctrl+C" onSelect={copySelection}>
        Copy
      </Item>
      <Item shortcut="Ctrl+G" onSelect={() => void groupSelection(nodeIds)}>
        Group Selection
      </Item>
      {allGroups && (
        <Item
          onSelect={() =>
            void (async () => {
              for (const id of nodeIds) await ungroupSelection(id);
            })()
          }
        >
          Ungroup All
        </Item>
      )}
      <Separator />
      <RadixContextMenu.Sub>
        <SubTrigger>Align</SubTrigger>
        <SubContent>
          {ALIGN_ITEMS.map(({ mode, label, min }, i) => (
            <Fragment key={mode}>
              {(i === 3 || i === 6) && <Separator />}
              <Item disabled={nodeIds.length < min} onSelect={() => align(mode)}>
                {label}
              </Item>
            </Fragment>
          ))}
        </SubContent>
      </RadixContextMenu.Sub>
      {colorableIds.length > 0 && <NodeColorMenu nodeIds={colorableIds} />}
      <Item onSelect={() => void setNodeInOverview(nodeIds, !allInOverview)}>
        {allInOverview ? "Remove from Overview" : "Add to Overview"}
      </Item>
      <Item disabled={freezeIds.length === 0} onSelect={() => openFreezeDialog(freezeIds)}>
        {freezeIds.length > 1 ? `Freeze ${freezeIds.length} Chains…` : "Freeze…"}
      </Item>
      <Separator />
      <Item shortcut="Del" danger onSelect={() => selected.length > 0 && void removeNodes(selected)}>
        Delete {nodeIds.length} Nodes
      </Item>
    </Content>
  );
}

// Only two items: the Overview never changes topology.
// There is deliberately no pane menu either.
export function OverviewNodeMenuContent({ nodeId }: { nodeId: number }) {
  const revealNodeInGraph = useGraphStore((s) => s.revealNodeInGraph);
  const setNodeInOverview = useGraphStore((s) => s.setNodeInOverview);

  return (
    <Content>
      <Item onSelect={() => revealNodeInGraph(nodeId)}>Reveal in Graph</Item>
      <Item danger onSelect={() => void setNodeInOverview([nodeId], false)}>
        Remove from Overview
      </Item>
    </Content>
  );
}

// Lists the pre-filtered kinds it is handed.
export function ConnectDropMenuContent({
  kinds,
  onAddNode,
}: {
  kinds: PaletteNodeKind[];
  onAddNode: (kind: PaletteNodeKind) => void;
}) {
  return (
    <Content>
      {kinds.map((kind) => (
        <Item key={kind} onSelect={() => onAddNode(kind)}>
          {LABELS[kind]}
        </Item>
      ))}
    </Content>
  );
}

export function EdgeMenuContent({ edgeId }: { edgeId: number }) {
  const deleteEdge = useGraphStore((s) => s.deleteEdge);
  return (
    <Content>
      <Item danger onSelect={() => void deleteEdge(edgeId)}>
        Delete Wire
      </Item>
    </Content>
  );
}

export function PaneMenuContent({
  position,
  onAddNode,
}: {
  position: { x: number; y: number };
  onAddNode: (kind: PaletteNodeKind, position: { x: number; y: number }) => void;
}) {
  const clipboard = useGraphStore((s) => s.clipboard);
  const pasteClipboard = useGraphStore((s) => s.pasteClipboard);
  const selectAll = useGraphStore((s) => s.selectAll);

  return (
    <Content>
      <RadixContextMenu.Sub>
        <SubTrigger>Add Node</SubTrigger>
        <SubContent>
          {PALETTE_KINDS.map((kind) => (
            <Item key={kind} onSelect={() => onAddNode(kind, position)}>
              {LABELS[kind]}
            </Item>
          ))}
        </SubContent>
      </RadixContextMenu.Sub>
      <Item shortcut="Ctrl+V" disabled={clipboard.length === 0} onSelect={() => void pasteClipboard(position)}>
        Paste
      </Item>
      <Separator />
      <Item shortcut="Ctrl+A" onSelect={selectAll}>
        Select All
      </Item>
    </Content>
  );
}
