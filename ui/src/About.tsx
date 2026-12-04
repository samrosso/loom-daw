/**
 * Help > About Loom: version, copyright, the licence notice and the links
 * a user of an AGPL program should be able to reach (its source and the
 * licence text). Third-party notices open from the file the installer and
 * the portable zip put next to Loom.exe; a development build has none, so
 * that button hides. Same Radix Dialog shell as Shortcuts.tsx.
 */
import * as Dialog from "@radix-ui/react-dialog";
import { useEffect, useState } from "react";
import { getAppInfo, openAppLink } from "@/bridge";
import type { AppInfo, AppLinkTarget } from "@/types";
import logoUrl from "@/assets/logo.svg";

export function AboutDialog({ open, onOpenChange }: { open: boolean; onOpenChange: (open: boolean) => void }) {
  const [info, setInfo] = useState<AppInfo | null>(null);

  useEffect(() => {
    if (!open || info) return;
    getAppInfo().then(setInfo, () => setInfo(null));
  }, [open, info]);

  const link = (target: AppLinkTarget) => void openAppLink(target);
  const hasSource = !!info?.sourceUrl;

  return (
    <Dialog.Root open={open} onOpenChange={onOpenChange}>
      <Dialog.Portal>
        <Dialog.Overlay className="panel-dialog__overlay" />
        <Dialog.Content className="panel-dialog__content about-dialog__content">
          <div className="about-dialog__header">
            <img className="about-dialog__logo" src={logoUrl} alt="" />
            <div>
              <Dialog.Title className="panel-dialog__title">Loom</Dialog.Title>
              <Dialog.Description className="panel-dialog__description">
                {info ? `Version ${info.version}` : "A node-based DAW"}
              </Dialog.Description>
            </div>
          </div>

          <div className="about-dialog__body">
            {info?.copyright && <p className="about-dialog__text">{info.copyright}</p>}
            <p className="about-dialog__text">
              Loom is free software under the GNU Affero General Public License, version 3 or later. You may
              redistribute and modify it under those terms.
            </p>
            <p className="about-dialog__text">
              It comes with absolutely no warranty, to the extent permitted by law. See the licence for details.
            </p>
            {hasSource && <p className="about-dialog__text about-dialog__text--muted">{info.sourceUrl}</p>}
          </div>

          <div className="panel-dialog__footer about-dialog__footer">
            <div className="about-dialog__links">
              {hasSource && (
                <button type="button" className="panel-button" onClick={() => link("source")}>
                  Source Code
                </button>
              )}
              <button type="button" className="panel-button" onClick={() => link("license")}>
                Licence
              </button>
              {info?.hasNotices && (
                <button type="button" className="panel-button" onClick={() => link("notices")}>
                  Third-Party Notices
                </button>
              )}
            </div>
            <Dialog.Close asChild>
              <button type="button" className="panel-button">
                Close
              </button>
            </Dialog.Close>
          </div>
        </Dialog.Content>
      </Dialog.Portal>
    </Dialog.Root>
  );
}
