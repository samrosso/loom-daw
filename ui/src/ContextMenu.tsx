/**
 * Right-click context menus for the canvas — classic node-editor UX
 * (Blender-node-editor-inspired), wired from Canvas.tsx's
 * onNodeContextMenu/onEdgeContextMenu/onPaneContextMenu into one wrapping
 * `@radix-ui/react-context-menu` Root/Trigger around the whole canvas.
 * Radix handles cursor-position/viewport-flip positioning itself — nothing
 * here does manual x/y math.
 *
 * This is the first real usage of `@radix-ui/react-context-menu` in the app
 * (a new dependency, same family/API shape as the already-used
 * `@radix-ui/react-dialog`/`@radix-ui/react-popover`) — added rather than
 * repurposing the already-installed-but-unused `@radix-ui/react-dropdown-menu`,
 * since a right-click menu with a submenu (Add Node ▸) and correct
 * viewport-edge flipping is squarely in the "genuinely needs a
 * portal/positioning-aware primitive" camp this app already reserves Radix
 * for (Dialog, Popover), not the "simple enough to hand-roll" camp
 * (Knob, SearchableSelect).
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
// Bare re-export — AudioLoop editor Tier 1 §4.10/§6 step 6 needs the raw
// `<Sub>` wrapper itself (a plain open-state provider, no DOM/styling of its
// own) alongside SubTrigger/SubContent below to build its own Stretch
// submenu, the same way PaneMenuContent's "Add Node ▸" already does one
// section down — no reason to make a second file import
// `@radix-ui/react-context-menu` directly just for this one un-styled piece.
export const Sub = RadixContextMenu.Sub;

// Content/Item/Separator/SubTrigger/SubContent below are exported (AudioLoop
// editor Tier 1 §4.10/§6 step 6) so AudioLoopEditor.tsx can compose its own
// clip/track-header/empty-lane menus out of the SAME shared box chrome —
// popup-surface/popup-surface__item plus this file's own context-menu__*
// rules — instead of restyling a menu from scratch or duplicating these five
// tiny wrappers. Nothing here pulls in canvas-specific logic (NodeMenuContent
// etc. below stay exactly as they were, still module-private in spirit —
// just not the only things this file exports anymore).
export function Content({
  children,
  onCloseAutoFocus,
}: {
  children: ReactNode;
  // A menu item that opens a popover takes focus away from the trigger.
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

// sticky="always": Radix's default "partial" keeps a submenu glued to its
// trigger row, so a tall submenu opened near the window's bottom edge
// overflowed off screen. "always" lets it slide back inside the viewport,
// same as the top-level menu does. collisionPadding keeps a small gap from
// the edge; the CSS max-height scrolls it if it is taller than the window.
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

// Canvas context menu: node background color — a curated palette plus a
// free-form custom picker, per this feature's own brief (unlike
// NoteNode.tsx's own fixed eight-token-key set — see lib/nodeColor.ts's own
// top comment for why this one stores a literal hex instead of a key).
// Acts on every id in `nodeIds` (callers already strip Note nodes, which
// own a separate color system). The active-swatch ring and the custom
// `<input>`'s starting value show the color those nodes SHARE, or nothing
// when they disagree; "Reset Color" shows as soon as any of them has one.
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
            // preventDefault keeps this submenu open — Radix's default is to
            // close on select, but a native <input type="color"> opens its
            // own OS-level popup asynchronously; if the input were unmounted
            // the instant this fires, the click that was meant to open that
            // popup would have nothing left to act on.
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

// Single-node menu. A right-click on a node that is part of a multi-node
// selection opens SelectionMenuContent below instead (Canvas.tsx decides),
// so every item here acts on the right-clicked node alone.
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
  // Subgraph freeze: any node with an audio output can be frozen; any
  // member of a frozen set unfreezes the whole set. The backend checks the
  // rest (live inputs, a set that changed) and says why in the dialog.
  const isFrozen = node?.data.frozenBy !== undefined;
  const canFreeze = canFreezeNode(node?.data);
  // Overview panel: mirrors what the right-clicked node's OWN reference
  // state currently is, not the whole selection's — same as every other
  // item here that reads a single node's flag (see isGroup just above).
  // "Add"/"Remove" acts on selectedIds regardless, matching Duplicate/
  // Delete's own "whole effective selection" contract.
  const isInOverview = !!node?.data.inOverview;
  // Parallel graph render: the right-clicked plugin's own flag, applied to
  // every selected plugin, same pattern as Overview just above.
  const isPlugin = node?.data.kind === "plugin";
  const isAudioThreadOnly = !!node?.data.audioThreadOnly;
  const selectedPluginIds = selectedIds.filter((id) => nodes.find((n) => Number(n.id) === id)?.data.kind === "plugin");
  // Note already owns a completely separate color system (noteColor, a
  // token key, set via its own toolbar swatches — see NoteNode.tsx's own
  // top comment) and deliberately never composes the shared .node-box shell
  // this menu's own Color submenu targets, so offering it here would be a
  // dead control with zero visual effect on a Note.
  const isNote = node?.data.kind === "note";
  // Arrangement panel: switches, Audio Loops and Piano Rolls, the
  // right-clicked node's own state, applied to every selected one, same
  // wording pattern as Overview.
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
  // Resampler node design: "Convert to Sampler" / "Copy to Sampler" are
  // specified as context-menu entries on the node (the node's own strip
  // carries only the Copy variant, which is the non-destructive one) — both
  // resolve the node's CURRENTLY SELECTED section natively, so they're only
  // offered once there is one.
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

// Multi-selection menu: opened by a right-click on React Flow's selection
// box (onSelectionContextMenu) or on any node that belongs to a selection
// of two or more (Canvas.tsx routes both here). Only items that make sense
// for several nodes at once — single-node items like Dissolve, Save as
// Preset or Enter Group stay on NodeMenuContent. Every item acts on
// `nodeIds`, which Canvas.tsx already scoped to the visible group level.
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
  // Subgraph freeze: one freeze per selected chain's last node. Read fresh
  // on open, edges are not subscribed here.
  const freezeIds = freezeTargets(nodeIds, nodes, useGraphStore.getState().edges);

  // Same two steps a multi-node drag takes: React Flow-style position
  // changes for instant local feedback, then onNodeDragStop to persist.
  // Positions are read fresh from the store here, not from `nodes` above,
  // which deliberately ignores position.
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

// Overview panel: the Overview's own node context menu — deliberately just
// two items, both from the removed spec 2026-08-28-overview-panel-design (git history)'s "Gestures" section. No Duplicate/
// Copy/Dissolve/Save as Preset/Group/Delete here — the Overview can never
// change graph topology, and this menu is one of the places that promise
// is enforced, not just the suppressed node-renderer controls. There is
// also deliberately no pane menu for the Overview (see that same section)
// — a pane menu would put Add Node/Paste one right-click away from a
// canvas that's supposed to be incapable of touching the graph.
//
// Wired up by OverviewCanvas.tsx's own <ContextMenu.Root>/
// onNodeContextMenu pair, which mirrors Canvas.tsx's menuTarget idiom
// minus its edge and pane cases.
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

// Ctrl-drag a cable and drop it in the void — Canvas.tsx's handleConnectEnd
// pre-filters PALETTE_KINDS down to the ones with a port matching the
// dragged handle's own kind/direction, so this just lists whatever it was
// handed (no PALETTE_KIND_PORTS import here — that table lives in
// Canvas.tsx and this stays a dumb list, same "don't reach across for
// canvas-only tables" boundary the rest of this file already keeps).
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
