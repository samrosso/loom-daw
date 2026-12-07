import * as Dialog from "@radix-ui/react-dialog";
import type { ReactNode } from "react";

interface PanelDialogProps {
  open: boolean;
  onOpenChange: (open: boolean) => void;
  title: ReactNode;
  description?: ReactNode;
  /** Shown left of the title and description. */
  icon?: ReactNode;
  className?: string;
  footer: ReactNode;
  footerClassName?: string;
  /** Blocks Escape, outside clicks and Close while work runs. */
  locked?: boolean;
  onOpenAutoFocus?: (e: Event) => void;
  children?: ReactNode;
}

export function PanelDialog({
  open,
  onOpenChange,
  title,
  description,
  icon,
  className,
  footer,
  footerClassName,
  locked = false,
  onOpenAutoFocus,
  children,
}: PanelDialogProps) {
  const block = (e: Event) => locked && e.preventDefault();
  const heading = (
    <>
      <Dialog.Title className="panel-dialog__title">{title}</Dialog.Title>
      {description != null && <Dialog.Description className="panel-dialog__description">{description}</Dialog.Description>}
    </>
  );
  return (
    <Dialog.Root open={open} onOpenChange={(next) => (next || !locked) && onOpenChange(next)}>
      <Dialog.Portal>
        <Dialog.Overlay className="panel-dialog__overlay" />
        <Dialog.Content
          className={className ? `panel-dialog__content ${className}` : "panel-dialog__content"}
          {...(description == null ? { "aria-describedby": undefined } : {})}
          onOpenAutoFocus={onOpenAutoFocus}
          onEscapeKeyDown={block}
          onPointerDownOutside={block}
          onInteractOutside={block}
        >
          {icon ? (
            <div className="panel-dialog__header">
              {icon}
              <div>{heading}</div>
            </div>
          ) : (
            heading
          )}
          {children}
          <div className={footerClassName ? `panel-dialog__footer ${footerClassName}` : "panel-dialog__footer"}>{footer}</div>
        </Dialog.Content>
      </Dialog.Portal>
    </Dialog.Root>
  );
}

export function PanelDialogClose({ label = "Close" }: { label?: string }) {
  return (
    <Dialog.Close asChild>
      <button type="button" className="panel-button">
        {label}
      </button>
    </Dialog.Close>
  );
}
