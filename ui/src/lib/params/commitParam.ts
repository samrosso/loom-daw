import { useGraphStore } from "@/store";

/** Optimistic live value, then one undoable commit. */
export function commitParam(nodeId: number, paramId: number, value: number): Promise<void> {
  const { setParamValueLive, setParamValue } = useGraphStore.getState();
  setParamValueLive(nodeId, paramId, value);
  return setParamValue(nodeId, paramId, value);
}
