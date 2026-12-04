/**
 * Static reference for the canvas's classic node-editor shortcuts
 * (Blender-node-editor-inspired) — duplicate/copy/paste/select-all/dissolve,
 * the right-click menus, the Shift+click wire delete / Shift+drag
 * hot-swap gestures, Ctrl+drag box-select, Ctrl+click port auto-connect,
 * and Alt-on-drop to skip wire splicing.
 *
 * One modifier convention runs through the whole app, and every editor
 * (canvas, Arrangement, Audio Loop, Piano Roll, Curve LFO, Oscillator
 * waveform) follows it:
 *   Ctrl  adds: Ctrl+click adds to / toggles a selection, Ctrl+drag box
 *         selects, Ctrl+click a port wires it.
 *   Shift removes: Shift+click deletes a wire, clip, note or point. While
 *         dragging a knob or a point, Shift is the fine (precise) drag.
 *   Alt   frees: Alt while dragging or dropping ignores the grid (and the
 *         wire splice on the canvas); Alt+click splits a clip; Alt-drag
 *         paints an automation curve.
 * Keep new gestures inside this table rather than inventing a fourth
 * meaning for any of the three keys.
 * Copies Settings.tsx's exact Radix Dialog
 * structure/styling verbatim; unlike Settings, this is pure static content
 * with no store wiring.
 */
import * as Dialog from "@radix-ui/react-dialog";
import type { ReactNode } from "react";

function Row({ keys, description }: { keys: string; description: string }) {
  return (
    <div className="shortcuts-row">
      <span className="shortcuts-row__description">{description}</span>
      <kbd className="shortcuts-row__keys">
        {keys}
      </kbd>
    </div>
  );
}

function Section({ title, children }: { title: string; children: ReactNode }) {
  return (
    <div className="shortcuts-section">
      <h3 className="shortcuts-section__title">{title}</h3>
      {children}
    </div>
  );
}

export function ShortcutsDialog({ open, onOpenChange }: { open: boolean; onOpenChange: (open: boolean) => void }) {
  return (
    <Dialog.Root open={open} onOpenChange={onOpenChange}>
      <Dialog.Portal>
        <Dialog.Overlay className="panel-dialog__overlay" />
        <Dialog.Content className="panel-dialog__content shortcuts-dialog__content">
          <Dialog.Title className="panel-dialog__title">Shortcuts</Dialog.Title>
          <Dialog.Description className="panel-dialog__description">
            Ctrl adds, Shift removes, Alt frees: the same three keys mean the same thing in every editor.
          </Dialog.Description>

          <div className="shortcuts-dialog__body">
            <Section title="Project">
              <Row keys="Ctrl+N" description="New project" />
              <Row keys="Ctrl+O" description="Open a project" />
              <Row keys="Ctrl+S" description="Save (asks for a file only the first time)" />
              <Row keys="Ctrl+Shift+S" description="Save as a new file" />
              <Row keys="Ctrl+E" description="Export the song" />
              <Row keys="Ctrl+," description="Settings" />
              <Row keys="F1" description="This list of shortcuts" />
            </Section>

            <Section title="Keyboard">
              <Row keys="Space" description="Play / Stop" />
              <Row keys="Ctrl+Space" description="Pause / resume from where it stopped" />
              <Row keys="R" description="Record automation on / off" />
              <Row keys="Tab" description="Hide / show the node palette" />
              <Row keys="Ctrl+Z" description="Undo" />
              <Row keys="Ctrl+Shift+Z / Ctrl+Y" description="Redo" />
              <Row keys="Delete / Backspace / X" description="Delete the selected node(s)/wire(s)" />
              <Row keys="Ctrl+D" description="Duplicate the selected node(s)" />
              <Row keys="Ctrl+C" description="Copy the selected node(s)" />
              <Row keys="Ctrl+V" description="Paste" />
              <Row keys="Ctrl+A" description="Select all nodes" />
              <Row keys="Ctrl+X" description="Dissolve the selected node (see below)" />
              <Row keys="Ctrl+G" description="Group the selected nodes (2+) — see below" />
              <Row keys="Ctrl+R" description="Rename the selected node, clip or marker" />
              <Row keys="Esc" description="Deselect all / close a menu" />
              <Row keys="F5" description="Reload the UI" />
              <Row keys="Ctrl+plus / Ctrl+minus" description="Zoom the whole interface in / out" />
              <Row keys="Ctrl+0" description="Reset the interface zoom to 100%" />
            </Section>

            <Section title="Right-click menus">
              <Row keys="Node" description="Duplicate, Copy, Dissolve, Group Selection, Delete" />
              <Row keys="Group" description="Enter Group, Ungroup" />
              <Row keys="Wire" description="Delete Wire" />
              <Row keys="Empty canvas" description="Add Node, Paste, Select All" />
            </Section>

            <Section title="Mouse">
              <Row keys="Shift+Click a wire" description="Delete that wire instantly" />
              <Row keys="Shift+drag onto a connected input" description="Replace its wire instead of adding a second one" />
              <Row keys="Ctrl+drag on empty canvas" description="Box-select every node inside the rectangle" />
              <Row keys="Alt while dropping a node" description="Place it without splicing it onto the wire under it" />
              <Row
                keys="Ctrl+Click a port"
                description="Wire it to the nearest compatible port — hold Ctrl to preview the cable first"
              />
            </Section>

            <Section title="Notes">
              <p className="shortcuts-note">
                <span className="shortcuts-note__term">Dissolve</span> needs at least one input wire and one output
                wire of the same kind (audio/midi/control) — it reconnects the first matching pair and removes the
                node (dropping any other wires), all as one undo step.
              </p>
              <p className="shortcuts-note shortcuts-note--spaced">
                <span className="shortcuts-note__term">Grouping</span> collapses the selected nodes into one box with
                its own Group Input and Group Output nodes inside — click a group's "Enter ▸" button to see and
                wire them. All audio/MIDI in or out of a group passes through those two nodes; add, rename, or
                remove a port directly on them (a "+" button on each) to change what the collapsed box exposes.
                Ungrouping promotes the group's members one level up (into whatever group it was itself inside, or
                the root if none) and removes its own Group Input/Output. Deleting a group instead removes
                everything inside it, nested groups included — grouping never changes how anything actually sounds,
                it's purely organizational.
              </p>
            </Section>

            <Section title="Arrangement panel">
              <Row keys="Drag on an empty lane" description="Draw a clip" />
              <Row keys="Ctrl+drag" description="Select every clip in the zone, on all lane kinds" />
              <Row keys="Ctrl+Click a clip" description="Add it to the selection, or remove it" />
              <Row keys="Shift+Click a clip" description="Delete it (the whole selection if it is part of one; it turns red under Shift)" />
              <Row keys="Alt+Click a clip" description="Split it at the snapped position (a cursor marks it while Alt is held)" />
              <Row keys="Alt while dragging a clip" description="Move or trim it off the grid" />
              <Row keys="Shift+Click an automation point" description="Delete it (it turns red under Shift)" />
              <Row keys="Ctrl+drag in an automation clip" description="Select a zone of its points" />
              <Row keys="Ctrl+Click an automation point" description="Add it to the point selection, or remove it" />
              <Row keys="Drag a selected point" description="Move the whole point selection" />
              <Row keys="Alt+drag on an automation clip" description="Paint a flat step into each grid cell" />
              <Row keys="Delete" description="Delete the selected points (or clips)" />
            </Section>

            <Section title="Editors (Audio Loop, Piano Roll, Curve LFO, Oscillator)">
              <Row keys="Click empty space / Double-click" description="Add a note (Piano Roll, Oscillator) or a point (Curve LFO)" />
              <Row keys="Shift+Click a note, point or clip" description="Delete it" />
              <Row keys="Ctrl+Click / Ctrl+drag" description="Add to the selection / box-select (Audio Loop, Curve LFO)" />
              <Row keys="Alt while dragging" description="Ignore the grid; Alt+Click an Audio Loop clip splits it" />
              <Row keys="Shift while dragging a point or knob" description="Fine (precise) drag" />
              <Row keys="Arrows (Shift: finer)" description="Nudge the selection (Audio Loop, Curve LFO)" />
            </Section>

            <Section title="Drum Kit and Drum Pattern">
              <Row keys="Click a pad / Enter / Space" description="Select the pad and play it" />
              <Row keys="Drop a sample on a pad" description="Load it onto that pad" />
              <Row keys="Click a step" description="Toggle a hit at velocity 100" />
              <Row keys="Shift+Click a step" description="Toggle an accent (velocity 127)" />
              <Row keys="Drag a lit step up or down" description="Set its velocity" />
            </Section>
          </div>

          <div className="panel-dialog__footer">
            <Dialog.Close asChild>
              <button
                type="button"
                className="panel-button"
              >
                Close
              </button>
            </Dialog.Close>
          </div>
        </Dialog.Content>
      </Dialog.Portal>
    </Dialog.Root>
  );
}
