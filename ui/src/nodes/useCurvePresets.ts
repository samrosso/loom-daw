/**
 * User curve library, cached at module scope.
 * Every save or delete re-lists from disk.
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
