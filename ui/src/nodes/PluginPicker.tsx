/**
 * Plugin load popover, styled like SamplePicker.
 * Lists scanned plugins, not raw files.
 * Favorites first, then vendors, one section open.
 * Keyboard stays in the search box throughout.
 */
import { useEffect, useRef, useState, type KeyboardEvent, type MouseEvent as ReactMouseEvent } from "react";
import * as Popover from "@radix-ui/react-popover";
import { useGraphStore } from "@/store";
import type { AvailablePluginDescriptor } from "@/types";
import { Chevron, KindIcon, SearchIcon, pluginSections } from "@/Palette";
import { StarButton } from "@/FileBrowser";
import { Checkbox } from "@/lib/Checkbox";
import { DismissiblePopoverContent } from "@/lib/DismissiblePopoverContent";
import { kindFamilyClass } from "@/lib/kindFamily";

// Shared fold state across picker instances.
// Undefined opens the first section.
let rememberedOpenSection: string | null | undefined = undefined;

type Row =
  | { type: "section"; key: string; label: string; count: number; open: boolean }
  | { type: "plugin"; key: string; plugin: AvailablePluginDescriptor; showVendor: boolean };

function PluginPickerPanel({ onPick }: { onPick: (pluginId: string, sandboxed: boolean) => void }) {
  const availablePlugins = useGraphStore((s) => s.availablePlugins);
  const scanning = useGraphStore((s) => s.scanning);
  const fetchAvailablePlugins = useGraphStore((s) => s.fetchAvailablePlugins);
  const setPluginFavorite = useGraphStore((s) => s.setPluginFavorite);

  const [query, setQuery] = useState("");
  const [sandboxed, setSandboxed] = useState(false);
  const [openSection, setOpenSection] = useState(rememberedOpenSection);
  const [cursor, setCursor] = useState<string | null>(null);
  const treeRef = useRef<HTMLDivElement>(null);

  useEffect(() => {
    void fetchAvailablePlugins();
  }, [fetchAvailablePlugins]);
  useEffect(() => {
    rememberedOpenSection = openSection;
  }, [openSection]);
  useEffect(() => {
    if (cursor === null) return;
    treeRef.current?.querySelector(`[data-row-key="${CSS.escape(cursor)}"]`)?.scrollIntoView({ block: "nearest" });
  }, [cursor]);

  const q = query.trim().toLowerCase();
  const matches = q
    ? availablePlugins.filter((p) => p.name.toLowerCase().includes(q) || (p.vendor ?? "").toLowerCase().includes(q))
    : [];

  const rows: Row[] = [];
  if (q) {
    for (const plugin of matches) rows.push({ type: "plugin", key: `search>${plugin.id}`, plugin, showVendor: true });
  } else {
    const sections = pluginSections(availablePlugins);
    const openKey = openSection === undefined ? sections[0]?.key : openSection;
    for (const { key, label, plugins } of sections) {
      const open = key === openKey;
      rows.push({ type: "section", key, label, count: plugins.length, open });
      if (!open) continue;
      // Vendor sections already name the vendor.
      const showVendor = label === "Favorites";
      for (const plugin of plugins) rows.push({ type: "plugin", key: `${key}>${plugin.id}`, plugin, showVendor });
    }
  }

  function activate(row: Row) {
    setCursor(row.key);
    if (row.type === "section") setOpenSection(row.open ? null : row.key);
    else onPick(row.plugin.id, sandboxed);
  }

  function onSearchKeyDown(e: KeyboardEvent<HTMLInputElement>) {
    const index = rows.findIndex((r) => r.key === cursor);
    const current = index === -1 ? null : rows[index];

    switch (e.key) {
      case "ArrowDown":
      case "ArrowUp": {
        e.preventDefault();
        const step = e.key === "ArrowDown" ? 1 : -1;
        const nextIndex = index === -1 ? (step > 0 ? 0 : rows.length - 1) : index + step;
        const next = rows[Math.min(rows.length - 1, Math.max(0, nextIndex))];
        if (next) setCursor(next.key);
        return;
      }
      case "ArrowRight":
      case "ArrowLeft": {
        // In a query, arrows move the caret.
        if (query !== "" || !current) return;
        e.preventDefault();
        if (e.key === "ArrowRight") {
          if (current.type !== "section") return;
          if (!current.open) activate(current);
          else if (rows[index + 1]) setCursor(rows[index + 1].key);
          return;
        }
        if (current.type === "section") {
          if (current.open) activate(current);
          return;
        }
        // Up to the owning section.
        const parent = rows.slice(0, index).reverse().find((r) => r.type === "section");
        if (parent) setCursor(parent.key);
        return;
      }
      case "Enter": {
        e.preventDefault();
        // "Type, Enter" loads the top hit.
        const target = current ?? (q ? rows[0] : undefined);
        if (target) activate(target);
        return;
      }
    }
  }

  // Rows never take focus from the search box.
  const keepFocus = (e: ReactMouseEvent) => e.preventDefault();

  function renderRow(row: Row) {
    const isCursor = cursor === row.key;

    if (row.type === "section") {
      return (
        <div
          key={row.key}
          data-row-key={row.key}
          aria-expanded={row.open}
          className={`palette__category-header palette__tree-root ${isCursor ? "sample-picker__root--cursor" : ""}`}
          onMouseDown={keepFocus}
          onClick={() => activate(row)}
        >
          <Chevron open={row.open} />
          <span className="palette__category-name palette__tree-root-name">{row.label}</span>
          <span className="palette__category-count">{row.count}</span>
        </div>
      );
    }

    const { plugin } = row;
    const vendor = plugin.vendor || "Unknown vendor";
    return (
      <div
        key={row.key}
        data-row-key={row.key}
        aria-selected={isCursor}
        className={`palette__tree-row ${kindFamilyClass("plugin")} ${isCursor ? "palette__tree-row--selected" : ""}`}
        title={`${vendor} · ${plugin.format}\nClick to load`}
        onMouseDown={keepFocus}
        onClick={() => activate(row)}
      >
        <span aria-hidden className="palette__tree-chevron" />
        <KindIcon kind="plugin" />
        <span className="truncate-fill palette__entry-label">{plugin.name}</span>
        {row.showVendor && <span className="palette__tree-tag">{vendor}</span>}
        <span className="palette__tree-tag">{plugin.format}</span>
        <StarButton
          entry={{ isFavorite: plugin.favorite }}
          onToggle={() => void setPluginFavorite(plugin.id, !plugin.favorite)}
        />
      </div>
    );
  }

  return (
    <>
      <div className="palette__search">
        <span className="palette__search-icon-wrap">
          <SearchIcon />
        </span>
        <input
          type="text"
          autoFocus
          value={query}
          onChange={(e) => {
            setQuery(e.target.value);
            setCursor(null);
          }}
          onKeyDown={onSearchKeyDown}
          placeholder="Search plugins…"
          title="Arrows move and fold, Enter loads"
          className="palette__search-input"
        />
      </div>
      {scanning && (
        <p className="palette__scanning-note">
          <span aria-hidden className="palette__scanning-dot" />
          Scanning…
        </p>
      )}
      <div ref={treeRef} className="palette__tree sample-picker__tree">
        {rows.map(renderRow)}
        {availablePlugins.length === 0 && (
          <p className="palette__empty-message">
            {scanning ? "Building catalogue…" : "No plugins found — add a folder in Settings."}
          </p>
        )}
        {availablePlugins.length > 0 && q && matches.length === 0 && <p className="palette__empty-message">No matches</p>}
      </div>
      <div className="sample-picker__footer">
        <label
          className="plugin-picker__sandbox"
          title="Runs in its own isolated process — a crash there won't take down the rest of the graph."
        >
          <Checkbox checked={sandboxed} onChange={setSandboxed} />
          Run in isolated process
        </label>
        <span aria-hidden className="sample-picker__hint">
          ↑↓ ←→ Enter
        </span>
      </div>
    </>
  );
}

export function PluginPicker({ nodeId }: { nodeId: number }) {
  const instantiatePlugin = useGraphStore((s) => s.instantiatePlugin);
  const isLoading = useGraphStore((s) => s.instantiating[nodeId] ?? false);
  const [open, setOpen] = useState(false);

  return (
    <Popover.Root open={open} onOpenChange={setOpen}>
      <Popover.Trigger asChild>
        <button type="button" disabled={isLoading} className="nodrag plugin-device-node__picker-trigger">
          {isLoading ? "Loading…" : "Choose Plugin…"}
        </button>
      </Popover.Trigger>
      <Popover.Portal>
        <DismissiblePopoverContent
          onClose={() => setOpen(false)}
          side="right"
          align="start"
          sideOffset={8}
          className="nodrag sample-picker plugin-picker popup-surface"
        >
          {/* Mounted only while open: fresh each time. */}
          <PluginPickerPanel
            onPick={(pluginId, sandboxed) => {
              setOpen(false);
              void instantiatePlugin(nodeId, pluginId, sandboxed);
            }}
          />
        </DismissiblePopoverContent>
      </Popover.Portal>
    </Popover.Root>
  );
}
