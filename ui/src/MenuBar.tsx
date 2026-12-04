/**
 * Classic File/Edit/Help menu bar for the Toolbar (App.tsx) — replaces the
 * flat Undo/Redo buttons that used to sit directly in the header and the
 * Save Project…/Open Project… buttons that used to sit in Canvas.tsx's own
 * top-right Panel, plus folds the header's old standalone ⚙ Settings/
 * ⌨ Shortcuts buttons in under File/Help respectively, so every
 * document-/app-level action lives in one place instead of scattered across
 * the header and the canvas overlay.
 *
 * First real usage of `@radix-ui/react-dropdown-menu` in the app — it's been
 * an installed-but-unused dependency since the classic node-editor UX pass
 * (see ContextMenu.tsx's own top comment), which reached for
 * `@radix-ui/react-context-menu` instead for its right-click (not
 * click-to-open) use case. A click-to-open menu bar is exactly the case
 * dropdown-menu is for; styling below mirrors ContextMenu.tsx's
 * Content/Item/Separator classes verbatim so the two menu systems look like
 * one family.
 */
import * as DropdownMenu from "@radix-ui/react-dropdown-menu";
import { useEffect, useState, type ReactNode } from "react";
import { useGraphStore } from "@/store";
import { confirmDialog } from "@/ConfirmDialog";
import { listExamples } from "@/bridge";

function MenuButton({ label, children }: { label: string; children: ReactNode }) {
  return (
    <DropdownMenu.Root>
      <DropdownMenu.Trigger asChild>
        <button
          type="button"
          className="menu-bar__trigger"
        >
          {label}
        </button>
      </DropdownMenu.Trigger>
      <DropdownMenu.Portal>
        <DropdownMenu.Content
          align="start"
          sideOffset={4}
          className="menu-bar__content popup-surface popup-menu popup-surface--wide"
        >
          {children}
        </DropdownMenu.Content>
      </DropdownMenu.Portal>
    </DropdownMenu.Root>
  );
}

function MenuItem({
  children,
  shortcut,
  onSelect,
  disabled,
}: {
  children: ReactNode;
  shortcut?: string;
  onSelect: () => void;
  disabled?: boolean;
}) {
  return (
    <DropdownMenu.Item
      disabled={disabled}
      onSelect={onSelect}
      className="menu-bar__item popup-surface__item"
    >
      <span>{children}</span>
      {shortcut && <span className="menu-bar__shortcut">{shortcut}</span>}
    </DropdownMenu.Item>
  );
}

function MenuSeparator() {
  return <DropdownMenu.Separator className="menu-bar__separator" />;
}

/** File > Examples ▸: the example projects compiled into Loom.exe. The
 *  list never changes while the app runs, so it is fetched once. */
function ExamplesMenu() {
  const [names, setNames] = useState<string[]>([]);
  useEffect(() => {
    listExamples().then(setNames, () => setNames([]));
  }, []);

  if (names.length === 0) return null;

  return (
    <DropdownMenu.Sub>
      <DropdownMenu.SubTrigger className="menu-bar__item menu-bar__sub-trigger popup-surface__item">
        <span>Examples</span>
        <span className="menu-bar__shortcut">▸</span>
      </DropdownMenu.SubTrigger>
      <DropdownMenu.Portal>
        <DropdownMenu.SubContent
          sticky="always"
          collisionPadding={8}
          className="menu-bar__content popup-surface popup-menu"
        >
          {names.map((name) => (
            <MenuItem key={name} onSelect={() => confirmOpenExample(name)}>
              {name}
            </MenuItem>
          ))}
        </DropdownMenu.SubContent>
      </DropdownMenu.Portal>
    </DropdownMenu.Sub>
  );
}

/** An example replaces the current project, so ask first, like New Project. */
function confirmOpenExample(name: string) {
  void confirmDialog({
    title: `Open the example ${name}?`,
    message: "Any unsaved changes will be lost. The example opens untitled, so saving makes your own copy.",
    confirmLabel: "Open Example",
    danger: true,
  }).then((ok) => {
    if (ok) void useGraphStore.getState().openExample(name);
  });
}

/** File > New Project and Ctrl+N: asks first, since unsaved work is lost. */
export function confirmNewProject() {
  void confirmDialog({
    title: "Start a new project?",
    message: "Any unsaved changes will be lost.",
    confirmLabel: "New Project",
    danger: true,
  }).then((ok) => {
    if (ok) void useGraphStore.getState().newProject();
  });
}

export function MenuBar({
  onOpenSettings,
  onOpenShortcuts,
  onOpenExportSong,
  onOpenAbout,
}: {
  onOpenSettings: () => void;
  onOpenShortcuts: () => void;
  onOpenExportSong: () => void;
  onOpenAbout: () => void;
}) {
  const canUndo = useGraphStore((s) => s.canUndo);
  const canRedo = useGraphStore((s) => s.canRedo);
  const undo = useGraphStore((s) => s.undo);
  const redo = useGraphStore((s) => s.redo);
  const saveProject = useGraphStore((s) => s.saveProject);
  const loadProject = useGraphStore((s) => s.loadProject);

  return (
    <div className="menu-bar">
      <MenuButton label="File">
        <MenuItem shortcut="Ctrl+N" onSelect={confirmNewProject}>
          New Project…
        </MenuItem>
        <MenuSeparator />
        <MenuItem shortcut="Ctrl+S" onSelect={() => void saveProject()}>
          Save Project
        </MenuItem>
        <MenuItem shortcut="Ctrl+Shift+S" onSelect={() => void saveProject(true)}>
          Save Project As…
        </MenuItem>
        <MenuItem shortcut="Ctrl+O" onSelect={() => void loadProject()}>
          Open Project…
        </MenuItem>
        <ExamplesMenu />
        <MenuSeparator />
        <MenuItem shortcut="Ctrl+E" onSelect={onOpenExportSong}>
          Export Song…
        </MenuItem>
        <MenuSeparator />
        <MenuItem shortcut="Ctrl+," onSelect={onOpenSettings}>
          Settings…
        </MenuItem>
      </MenuButton>
      <MenuButton label="Edit">
        <MenuItem shortcut="Ctrl+Z" disabled={!canUndo} onSelect={() => void undo()}>
          Undo
        </MenuItem>
        <MenuItem shortcut="Ctrl+Shift+Z / Ctrl+Y" disabled={!canRedo} onSelect={() => void redo()}>
          Redo
        </MenuItem>
      </MenuButton>
      <MenuButton label="Help">
        <MenuItem shortcut="F1" onSelect={onOpenShortcuts}>
          Shortcuts…
        </MenuItem>
        <MenuSeparator />
        <MenuItem onSelect={onOpenAbout}>About Loom…</MenuItem>
      </MenuButton>
    </div>
  );
}
