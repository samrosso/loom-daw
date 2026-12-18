/** File, Edit and Help menu bar for the Toolbar. */
import * as DropdownMenu from "@radix-ui/react-dropdown-menu";
import { useEffect, useState, type ReactNode } from "react";
import { useGraphStore } from "@/store";
import { confirmDialog } from "@/ConfirmDialog";
import {
  clearRecentProjects,
  listExamples,
  listRecentProjects,
  openRecentProject,
  type RecentProject,
} from "@/bridge";
import { SUB_ALIGN_OFFSET, SUB_SIDE_OFFSET, SubChevron } from "@/lib/ContextMenu";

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
  title,
}: {
  children: ReactNode;
  shortcut?: string;
  onSelect: () => void;
  disabled?: boolean;
  title?: string;
}) {
  return (
    <DropdownMenu.Item
      title={title}
      disabled={disabled}
      onSelect={onSelect}
      className="context-menu__item popup-surface__item"
    >
      <span className="context-menu__text">{children}</span>
      {shortcut && <span className="context-menu__shortcut">{shortcut}</span>}
    </DropdownMenu.Item>
  );
}

function MenuSeparator() {
  return <DropdownMenu.Separator className="context-menu__separator" />;
}

/** Built-in example projects, fetched once. */
function ExamplesMenu() {
  const [names, setNames] = useState<string[]>([]);
  useEffect(() => {
    listExamples().then(setNames, () => setNames([]));
  }, []);

  if (names.length === 0) return null;

  return (
    <DropdownMenu.Sub>
      <DropdownMenu.SubTrigger className="context-menu__item context-menu__sub-trigger popup-surface__item">
        <span className="context-menu__text">Examples</span>
        <SubChevron />
      </DropdownMenu.SubTrigger>
      <DropdownMenu.Portal>
        <DropdownMenu.SubContent
          sticky="always"
          collisionPadding={8}
          sideOffset={SUB_SIDE_OFFSET}
          alignOffset={SUB_ALIGN_OFFSET}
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

/** Refetched each time the File menu opens. */
function RecentProjectsMenu() {
  const [projects, setProjects] = useState<RecentProject[]>([]);
  useEffect(() => {
    listRecentProjects().then(setProjects, () => setProjects([]));
  }, []);

  const open = (project: RecentProject) => {
    void openRecentProject(project.path).then((ok) => {
      if (!ok) useGraphStore.setState({ lastError: `Could not open ${project.name}.` });
    });
  };

  return (
    <DropdownMenu.Sub>
      <DropdownMenu.SubTrigger
        disabled={projects.length === 0}
        className="context-menu__item context-menu__sub-trigger popup-surface__item"
      >
        <span className="context-menu__text">Open Recent</span>
        <SubChevron />
      </DropdownMenu.SubTrigger>
      <DropdownMenu.Portal>
        <DropdownMenu.SubContent
          sticky="always"
          collisionPadding={8}
          sideOffset={SUB_SIDE_OFFSET}
          alignOffset={SUB_ALIGN_OFFSET}
          className="menu-bar__content menu-bar__content--recent popup-surface popup-menu"
        >
          {projects.map((project) => (
            <MenuItem key={project.path} title={project.path} onSelect={() => open(project)}>
              {project.name}
            </MenuItem>
          ))}
          <MenuSeparator />
          <MenuItem onSelect={() => void clearRecentProjects().then(() => setProjects([]))}>
            Clear Recent
          </MenuItem>
        </DropdownMenu.SubContent>
      </DropdownMenu.Portal>
    </DropdownMenu.Sub>
  );
}

/** An example replaces the project, so ask first. */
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
        <RecentProjectsMenu />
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
