import { useEffect, useRef, useState, type ReactNode } from "react";
import { useGraphStore } from "@/store";
import { commitParam } from "@/lib/params/commitParam";
import { chipButtonClass } from "@/lib/buttonStyles";
import { RecordArmButton, recordArmState } from "@/lib/RecordArmButton";

// With atNextBar, Ctrl+click arms for the next bar line.
export function ArmRecordButton({
  nodeId,
  armParamId,
  armed,
  recording,
  waitingForBar = false,
  atNextBar = false,
}: {
  nodeId: number;
  armParamId: number;
  armed: boolean;
  recording: boolean;
  waitingForBar?: boolean;
  atNextBar?: boolean;
}) {
  const armRecordAtNextBar = useGraphStore((s) => s.armRecordAtNextBar);

  const state = recordArmState(armed, recording, waitingForBar);
  return (
    <RecordArmButton
      state={state}
      title={
        state === "waiting"
          ? "Waiting for the next bar - click to disarm"
          : armed
            ? "Disarm"
            : atNextBar
              ? "Arm for recording (Ctrl+click: start at the next bar)"
              : "Arm for recording"
      }
      onClick={(e) => {
        if (atNextBar && !armed && (e.ctrlKey || e.metaKey)) {
          void armRecordAtNextBar(nodeId, armParamId);
          return;
        }
        void commitParam(nodeId, armParamId, armed ? 0 : 1);
      }}
    >
      {state === "recording" ? "Recording" : state === "waiting" ? "Next bar" : state === "armed" ? "Armed" : "Arm"}
    </RecordArmButton>
  );
}

export interface TakeAction {
  label: string;
  title: string;
  run: () => Promise<unknown>;
}

// Refetches when a take finishes, no polling.
// Shown newest-first; index is oldest-first, as the backend counts.
// fetchTakes must be stable, such as a store action.
export function TakeHistoryPanel<T>({
  nodeId,
  recording,
  fetchTakes,
  name,
  detail,
  actions,
}: {
  nodeId: number;
  recording: boolean;
  fetchTakes: (nodeId: number) => Promise<T[]>;
  name: (take: T, index: number) => { text: string; title: string };
  detail?: (take: T) => ReactNode;
  actions: (take: T, index: number) => TakeAction[];
}) {
  const [takes, setTakes] = useState<T[]>([]);
  const [busyIndex, setBusyIndex] = useState<number | null>(null);
  const wasRecordingRef = useRef(recording);

  useEffect(() => {
    void fetchTakes(nodeId).then(setTakes);
  }, [nodeId, fetchTakes]);

  useEffect(() => {
    if (wasRecordingRef.current && !recording) {
      void fetchTakes(nodeId).then(setTakes);
    }
    wasRecordingRef.current = recording;
  }, [recording, nodeId, fetchTakes]);

  if (takes.length === 0) return null;

  return (
    <div className="take-history">
      {takes
        .map((take, index) => ({ take, index }))
        .reverse()
        .map(({ take, index }) => {
          const label = name(take, index);
          return (
            <div key={index} className="take-history__row">
              <span className="take-history__name" title={label.title}>
                {label.text}
              </span>
              <div className="take-history__actions">
                {detail?.(take)}
                {actions(take, index).map((action) => (
                  <button
                    key={action.label}
                    type="button"
                    title={action.title}
                    disabled={busyIndex === index}
                    onClick={async () => {
                      setBusyIndex(index);
                      try {
                        await action.run();
                      } finally {
                        setBusyIndex(null);
                      }
                    }}
                    className={chipButtonClass("action")}
                  >
                    {action.label}
                  </button>
                ))}
              </div>
            </div>
          );
        })}
    </div>
  );
}
