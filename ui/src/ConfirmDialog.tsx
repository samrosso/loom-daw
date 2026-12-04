/**
 * In-app window.confirm. The native one blocks the main thread.
 *
 * confirmDialog() resolves true on Confirm, false otherwise.
 * Concurrent requests queue.
 */
import { create } from "zustand";
import * as Dialog from "@radix-ui/react-dialog";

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
    <Dialog.Root key={request.id} open onOpenChange={(open) => !open && settle(request, false)}>
      <Dialog.Portal>
        <Dialog.Overlay className="panel-dialog__overlay" />
        <Dialog.Content
          className="panel-dialog__content confirm-dialog__content"
          {...(request.message ? {} : { "aria-describedby": undefined })}
          // Native confirm focuses OK, so Enter accepts: keep that.
          onOpenAutoFocus={(e) => {
            e.preventDefault();
            (e.currentTarget as HTMLElement).querySelector<HTMLButtonElement>(".confirm-dialog__accept")?.focus();
          }}
        >
          <Dialog.Title className="panel-dialog__title">{request.title}</Dialog.Title>
          {request.message && <Dialog.Description className="panel-dialog__description">{request.message}</Dialog.Description>}
          <div className="panel-dialog__footer confirm-dialog__footer">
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
          </div>
        </Dialog.Content>
      </Dialog.Portal>
    </Dialog.Root>
  );
}
