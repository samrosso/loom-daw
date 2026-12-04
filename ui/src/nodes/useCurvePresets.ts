/**
 * The user's curve library (Source/App/PresetListing.h's "Curve presets"),
 * for any curve editor. The list is cached at module scope so reopening an
 * editor shows it at once while a fresh listing loads behind it; every
 * save or delete re-lists from disk, the one source of truth.
 */
import { useCallback, useEffect, useState } from "react";
import * as bridge from "@/bridge";
import type { CurvePresetEntry } from "@/bridge";
import type { CurveLfoPoint } from "@/types";

let cachedPresets: CurvePresetEntry[] = [];

export function nextCurvePresetName(presets: CurvePresetEntry[]): string {
  const taken = new Set(presets.map((p) => p.name.toLowerCase()));
  for (let i = 1; ; i++) {
    const candidate = `Curve ${i}`;
    if (!taken.has(candidate.toLowerCase())) return candidate;
  }
}

export function useCurvePresets() {
  const [presets, setPresets] = useState<CurvePresetEntry[]>(cachedPresets);

  const reload = useCallback(async () => {
    try {
      const list = await bridge.listCurvePresets();
      cachedPresets = Array.isArray(list) ? list : [];
    } catch {
      cachedPresets = [];
    }
    setPresets(cachedPresets);
  }, []);

  useEffect(() => {
    void reload();
  }, [reload]);

  const save = useCallback(
    async (name: string, points: CurveLfoPoint[]) => {
      const result = await bridge.saveCurvePreset(name, points);
      await reload();
      return result.ok;
    },
    [reload]
  );

  const remove = useCallback(
    async (path: string) => {
      await bridge.deleteCurvePreset(path);
      await reload();
    },
    [reload]
  );

  return { presets, save, remove };
}
