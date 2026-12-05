import { useGraphStore } from "@/store";

/** Optimistic live value, then one undoable commit. */
export function commitParam(nodeId: number, paramId: number, value: number) {
  const { setParamValueLive, setParamValue } = useGraphStore.getState();
  setParamValueLive(nodeId, paramId, value);
  void setParamValue(nodeId, paramId, value);
}
