/**
 * In-app window.confirm. The native one blocks the main thread.
 *
 * confirmDialog() resolves true on Confirm, false otherwise.
 * Concurrent requests queue.
 */
import { create } from "zustand";
import { PanelDialog } from "@/lib/PanelDialog";

export interface ConfirmOptions {
  title: string;
  message?: string;
  confirmLabel?: string;   // default "OK"
  danger?: boolean;        // red confirm button, for a destructive action
}

interface ConfirmRequest extends ConfirmOptions {
  id: number;
  resolve: (accepted: boolean) => void;
}

const useConfirmQueue = create<{ queue: ConfirmRequest[] }>(() => ({ queue: [] }));
let nextRequestId = 1;

export function confirmDialog(options: ConfirmOptions): Promise<boolean> {
  return new Promise((resolve) => {
    const request = { ...options, id: nextRequestId++, resolve };
    useConfirmQueue.setState((s) => ({ queue: [...s.queue, request] }));
  });
}

function settle(request: ConfirmRequest, accepted: boolean) {
  const { queue } = useConfirmQueue.getState();
  if (queue[0] !== request) return;   // already settled
  useConfirmQueue.setState({ queue: queue.slice(1) });
  request.resolve(accepted);
}

export function ConfirmDialogHost() {
  const request = useConfirmQueue((s) => s.queue[0]);
  if (!request) return null;
  return (
    // Keyed per request, so autofocus works again.
    <PanelDialog
      key={request.id}
      open
      onOpenChange={(open) => !open && settle(request, false)}
      title={request.title}
      description={request.message || undefined}
      className="confirm-dialog__content"
      footerClassName="confirm-dialog__footer"
      // Native confirm focuses OK, so Enter accepts: keep that.
      onOpenAutoFocus={(e) => {
        e.preventDefault();
        (e.currentTarget as HTMLElement).querySelector<HTMLButtonElement>(".confirm-dialog__accept")?.focus();
      }}
      footer={
        <>
          <button type="button" className="panel-button" onClick={() => settle(request, false)}>
            Cancel
          </button>
          <button
            type="button"
            className={`panel-button confirm-dialog__accept ${request.danger ? "panel-button--danger" : "panel-button--primary"}`}
            onClick={() => settle(request, true)}
          >
            {request.confirmLabel ?? "OK"}
          </button>
        </>
      }
    />
  );
}
