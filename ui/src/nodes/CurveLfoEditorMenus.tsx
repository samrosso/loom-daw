/**
 * The Custom Curve editor's menus: the right-click point menu, the
 * right-click canvas menu and the header's Curves dropdown (the user's
 * curve library, useCurvePresets.ts). Pure presentation: every action is a
 * callback, CurveLfoEditor.tsx owns the points, selection and commits.
 */
import { useEffect, useRef, useState } from "react";
import * as DropdownMenu from "@radix-ui/react-dropdown-menu";
import {
  Content as CtxContent,
  Item as CtxItem,
  Separator as CtxSeparator,
  Sub as CtxSub,
  SubTrigger as CtxSubTrigger,
  SubContent as CtxSubContent,
} from "@/ContextMenu";
import { MIN_POINTS } from "@/nodes/curveLfoShared";
import {
  FACTORY_SHAPES,
  flipHorizontal,
  flipVertical,
  linearizeAll,
  POINT_X_EPSILON,
  SCALE_Y_PRESETS,
} from "@/nodes/curveLfoEditorMath";
import type { CurvePresetEntry } from "@/bridge";
import { chipButtonClass } from "@/lib/buttonStyles";
import { DragNumberInput } from "@/lib/drag/DragNumberInput";
import type { CurveLfoPoint } from "@/types";

// Keeps a menu's own keyboard handling (typeahead, Escape, arrows) from
// seeing keystrokes meant for a text field inside it.
function stopMenuKeys(e: React.KeyboardEvent) {
  e.stopPropagation();
}

// A "Set Values" row. Module-scope so its identity is stable across the
// panel's re-renders; nesting it would reset `text` on every keystroke.
function ExactValueInput({
  label,
  value,
  min,
  max,
  step,
  disabled,
  onCommit,
}: {
  label: string;
  value: number;
  min: number;
  max: number;
  step: number;
  disabled?: boolean;
  onCommit: (value: number) => void;
}) {
  return (
    <label className="curve-lfo-editor__value-row" onPointerDown={(e) => e.stopPropagation()}>
      <span>{label}</span>
      <DragNumberInput
        value={value}
        min={min}
        max={max}
        step={step}
        fineStep={step / 10}
        decimals={3}
        format={(v) => v.toFixed(3)}
        disabled={disabled}
        onCommit={(v) => {
          if (v !== null) onCommit(v);
        }}
        className="field-input curve-lfo-editor__value-input"
      />
    </label>
  );
}

export interface PointMenuActions {
  deleteIndices: (set: Set<number>) => void;
  copyIndices: (set: Set<number>) => void;
  setSegmentCurveForSet: (set: Set<number>, value: number) => void;
  bowSegmentsForSet: (set: Set<number>, amount: number) => void;
  setPointX: (index: number, x: number) => void;
  setPointY: (index: number, y: number) => void;
  setSegmentCurve: (index: number, value: number) => void;
  scaleSelectionY: (factor: number) => void;
}

export function PointMenu({
  points,
  index,
  selectedIndices,
  actions,
}: {
  points: CurveLfoPoint[];
  index: number;
  selectedIndices: Set<number>;
  actions: PointMenuActions;
}) {
  const p = points[index];
  if (!p) return null;
  const isFirst = index === 0;
  // A right-click on a point inside a multi-selection acts on all of it.
  const effective = selectedIndices.has(index) && selectedIndices.size > 1 ? selectedIndices : new Set([index]);
  const deletable = [...effective].filter((i) => i !== 0);
  const canDelete = deletable.length > 0 && points.length - deletable.length >= MIN_POINTS;
  const many = effective.size > 1;

  return (
    <CtxContent>
      <CtxItem shortcut="Del" danger disabled={!canDelete} onSelect={() => actions.deleteIndices(effective)}>
        {many ? `Delete ${effective.size} Points` : "Delete Point"}
      </CtxItem>
      <CtxItem shortcut="Ctrl+C" onSelect={() => actions.copyIndices(effective)}>
        {many ? "Copy Points" : "Copy Point"}
      </CtxItem>
      <CtxItem onSelect={() => actions.setSegmentCurveForSet(effective, 0)}>
        {many ? "Reset Tension (Selection)" : "Reset Tension"}
      </CtxItem>
      <CtxSub>
        <CtxSubTrigger>Segment Shape</CtxSubTrigger>
        <CtxSubContent>
          <CtxItem onSelect={() => actions.setSegmentCurveForSet(effective, 0)}>Linear</CtxItem>
          <CtxItem onSelect={() => actions.bowSegmentsForSet(effective, 0.5)}>Curve Up</CtxItem>
          <CtxItem onSelect={() => actions.bowSegmentsForSet(effective, -0.5)}>Curve Down</CtxItem>
          <CtxItem onSelect={() => actions.bowSegmentsForSet(effective, 0.9)}>Strong Curve Up</CtxItem>
          <CtxItem onSelect={() => actions.bowSegmentsForSet(effective, -0.9)}>Strong Curve Down</CtxItem>
        </CtxSubContent>
      </CtxSub>
      <CtxSub>
        <CtxSubTrigger>Set Values</CtxSubTrigger>
        <CtxSubContent>
          <ExactValueInput
            label="X"
            value={p.x}
            min={0}
            max={1 - POINT_X_EPSILON}
            step={0.001}
            disabled={isFirst}
            onCommit={(v) => actions.setPointX(index, v)}
          />
          <ExactValueInput label="Y" value={p.y} min={-1} max={1} step={0.01} onCommit={(v) => actions.setPointY(index, v)} />
          <ExactValueInput
            label="Tension"
            value={p.curve}
            min={-1}
            max={1}
            step={0.01}
            onCommit={(v) => actions.setSegmentCurve(index, v)}
          />
        </CtxSubContent>
      </CtxSub>
      {many && (
        <CtxSub>
          <CtxSubTrigger>Scale Selection</CtxSubTrigger>
          <CtxSubContent>
            {SCALE_Y_PRESETS.map((s) => (
              <CtxItem key={s.label} onSelect={() => actions.scaleSelectionY(s.factor)}>
                {s.label}
              </CtxItem>
            ))}
            <CtxItem onSelect={() => actions.scaleSelectionY(-1)}>Flip Y</CtxItem>
          </CtxSubContent>
        </CtxSub>
      )}
    </CtxContent>
  );
}

export interface CanvasMenuActions {
  paste: () => void;
  copyWholeCurve: () => void;
  selectAll: () => void;
  // Replaces the whole curve and clears the selection.
  replaceCurve: (points: CurveLfoPoint[]) => void;
  resetToDefault: () => void;
}

export function CanvasMenu({
  points,
  canPaste,
  presets,
  actions,
}: {
  points: CurveLfoPoint[];
  canPaste: boolean;
  presets: CurvePresetEntry[];
  actions: CanvasMenuActions;
}) {
  return (
    <CtxContent>
      <CtxItem shortcut="Ctrl+V" disabled={!canPaste} onSelect={actions.paste}>
        Paste
      </CtxItem>
      <CtxItem onSelect={actions.copyWholeCurve}>Copy Curve</CtxItem>
      <CtxItem shortcut="Ctrl+A" onSelect={actions.selectAll}>
        Select All
      </CtxItem>
      <CtxSeparator />
      <CtxSub>
        <CtxSubTrigger>Transforms</CtxSubTrigger>
        <CtxSubContent>
          <CtxItem onSelect={() => actions.replaceCurve(flipVertical(points))}>Flip Vertical</CtxItem>
          <CtxItem onSelect={() => actions.replaceCurve(flipHorizontal(points))}>Flip Horizontal</CtxItem>
          <CtxItem onSelect={() => actions.replaceCurve(linearizeAll(points))}>Linearize All</CtxItem>
          <CtxItem onSelect={actions.resetToDefault}>Reset to Default</CtxItem>
        </CtxSubContent>
      </CtxSub>
      <CtxSub>
        <CtxSubTrigger>Factory Shapes</CtxSubTrigger>
        <CtxSubContent>
          {FACTORY_SHAPES.map((shape) => (
            <CtxItem key={shape.label} onSelect={() => actions.replaceCurve(shape.build())}>
              {shape.label}
            </CtxItem>
          ))}
        </CtxSubContent>
      </CtxSub>
      {presets.length > 0 && (
        <CtxSub>
          <CtxSubTrigger>Saved Curves</CtxSubTrigger>
          <CtxSubContent>
            {presets.map((preset) => (
              <CtxItem key={preset.path} onSelect={() => actions.replaceCurve(preset.points.map((p) => ({ ...p })))}>
                {preset.name}
              </CtxItem>
            ))}
          </CtxSubContent>
        </CtxSub>
      )}
    </CtxContent>
  );
}

const DROPDOWN_ITEM_CLASS = "context-menu__item popup-surface__item";

// The header's Curves dropdown: save the current curve under a name, load
// a saved or factory curve, delete a saved one. Saving an existing name
// overwrites it (PresetListing.h's saveCurvePreset contract), so the field
// says so before the click.
export function CurvePresetsDropdown({
  presets,
  defaultName,
  onSave,
  onLoad,
  onDelete,
}: {
  presets: CurvePresetEntry[];
  defaultName: string;
  onSave: (name: string) => Promise<boolean>;
  onLoad: (points: CurveLfoPoint[]) => void;
  onDelete: (path: string) => void;
}) {
  const [open, setOpen] = useState(false);
  const [name, setName] = useState(defaultName);
  const nameRef = useRef<HTMLInputElement>(null);
  const [failed, setFailed] = useState(false);
  // A fresh suggestion each time the menu opens, not a stale one.
  useEffect(() => {
    if (open) {
      setName(defaultName);
      setFailed(false);
    }
  }, [open, defaultName]);
  // The name field, not the first item, takes focus: saving is the one
  // action here that needs typing. A frame later, after Radix has focused
  // the menu itself.
  useEffect(() => {
    if (!open) return;
    const frame = requestAnimationFrame(() => nameRef.current?.select());
    return () => cancelAnimationFrame(frame);
  }, [open]);

  const trimmed = name.trim();
  const overwrites = presets.some((p) => p.name.toLowerCase() === trimmed.toLowerCase());

  async function save() {
    if (!trimmed) return;
    const ok = await onSave(trimmed);
    if (ok) setOpen(false);
    else setFailed(true);
  }

  return (
    <DropdownMenu.Root open={open} onOpenChange={setOpen}>
      <DropdownMenu.Trigger asChild>
        <button type="button" className={chipButtonClass("neutral", "curve-lfo-editor__presets-trigger")} title="Save, load and delete curves">
          Curves
          <svg width="8" height="8" viewBox="0 0 8 8" aria-hidden>
            <path d="M1 2.5 L4 5.5 L7 2.5" fill="none" stroke="currentColor" strokeWidth="1.2" strokeLinecap="round" strokeLinejoin="round" />
          </svg>
        </button>
      </DropdownMenu.Trigger>
      <DropdownMenu.Portal>
        <DropdownMenu.Content
          align="end"
          collisionPadding={8}
          className="context-menu__content curve-lfo-editor__presets-menu popup-surface popup-menu popup-surface--wide"
        >
          <div className="curve-lfo-editor__preset-save" onKeyDown={stopMenuKeys}>
            <input
              ref={nameRef}
              type="text"
              value={name}
              onChange={(e) => {
                setName(e.target.value);
                setFailed(false);
              }}
              onKeyDown={(e) => {
                if (e.key === "Enter") void save();
              }}
              className="curve-lfo-editor__preset-name"
              aria-label="Curve name"
            />
            <button
              type="button"
              disabled={!trimmed}
              onClick={() => void save()}
              className="panel-button curve-lfo-editor__preset-save-button"
            >
              {overwrites ? "Overwrite" : "Save"}
            </button>
          </div>
          {failed && <div className="context-menu__label curve-lfo-editor__preset-error">Could not save this curve</div>}

          <DropdownMenu.Separator className="context-menu__separator" />
          <div className="context-menu__label">Saved</div>
          {presets.length === 0 && <div className="context-menu__label">None yet</div>}
          {presets.map((preset) => (
            <DropdownMenu.Item
              key={preset.path}
              onSelect={() => onLoad(preset.points.map((p) => ({ ...p })))}
              className={DROPDOWN_ITEM_CLASS}
            >
              <span>{preset.name}</span>
              <span className="context-menu__shortcut">{preset.points.length} pts</span>
            </DropdownMenu.Item>
          ))}

          <DropdownMenu.Separator className="context-menu__separator" />
          <div className="context-menu__label">Factory</div>
          {FACTORY_SHAPES.map((shape) => (
            <DropdownMenu.Item key={shape.label} onSelect={() => onLoad(shape.build())} className={DROPDOWN_ITEM_CLASS}>
              {shape.label}
            </DropdownMenu.Item>
          ))}

          {presets.length > 0 && (
            <>
              <DropdownMenu.Separator className="context-menu__separator" />
              <DropdownMenu.Sub>
                <DropdownMenu.SubTrigger className="context-menu__sub-trigger popup-surface__item">
                  Delete Saved
                  <span className="context-menu__shortcut">▸</span>
                </DropdownMenu.SubTrigger>
                <DropdownMenu.Portal>
                  <DropdownMenu.SubContent
                    sticky="always"
                    collisionPadding={8}
                    className="context-menu__content context-menu__content--sub curve-lfo-editor__presets-menu popup-surface popup-menu"
                  >
                    {presets.map((preset) => (
                      <DropdownMenu.Item
                        key={preset.path}
                        onSelect={() => onDelete(preset.path)}
                        className={`${DROPDOWN_ITEM_CLASS} context-menu__item--danger`}
                      >
                        {preset.name}
                      </DropdownMenu.Item>
                    ))}
                  </DropdownMenu.SubContent>
                </DropdownMenu.Portal>
              </DropdownMenu.Sub>
            </>
          )}
        </DropdownMenu.Content>
      </DropdownMenu.Portal>
    </DropdownMenu.Root>
  );
}
